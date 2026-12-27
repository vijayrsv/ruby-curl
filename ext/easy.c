#include <stdio.h>
#include <string.h>

#include "curl.h"

/* What curl_easy_perform() gives the multi handle it runs on by default. */
#define RB_CURL_DEFAULT_MAXCONNECTS 5

/* A write callback aborts the transfer by returning this, or any count but the one it was given. */
#ifndef CURL_WRITEFUNC_ERROR
#define CURL_WRITEFUNC_ERROR 0xFFFFFFFF
#endif

VALUE rb_cEasy;

static VALUE cStringIO;
static ID id_new, id_close;

static VALUE rb_curl_easy_strerror(VALUE self, VALUE errornum) {
	const char *error_str;

	error_str = curl_easy_strerror((CURLcode)NUM2INT(errornum));

	return rb_str_new2(error_str);
}

/* Copies an Array of Strings to a new curl_slist. An empty Array gives NULL, libcurl's empty list. */
static struct curl_slist *rb_strings_to_curl_slist(VALUE strs) {
	struct curl_slist *slist = NULL, *appended;
	VALUE str;
	long i;

	/* A string can raise here (a NUL byte), so all of them are looked at before anything is allocated. */
	for (i = 0; i < RARRAY_LEN(strs); i++) {
		str = RARRAY_AREF(strs, i);
		StringValueCStr(str);
	}

	for (i = 0; i < RARRAY_LEN(strs); i++) {
		appended = curl_slist_append(slist, RSTRING_PTR(RARRAY_AREF(strs, i)));
		if (!appended) {
			curl_slist_free_all(slist);
			rb_memerror();
		}
		slist = appended;
	}

	return slist;
}

/* The elements of an Array as Strings. Converting them can run Ruby code (#to_str). */
static VALUE rb_array_to_strings(VALUE arr) {
	VALUE strs, str;
	long i;

	if (TYPE(arr) != T_ARRAY)
		rb_raise(rb_eTypeError, "Array is required.");

	strs = rb_ary_new();
	for (i = 0; i < RARRAY_LEN(arr); i++) {
		str = RARRAY_AREF(arr, i);
		StringValue(str);
		rb_ary_push(strs, str);
	}

	return strs;
}

static inline VALUE curl_slist_to_rb_array(struct curl_slist *slist) {
	VALUE arr = rb_ary_new();

	while (slist) {
		rb_ary_push(arr, rb_str_new_cstr(slist->data));
		slist = slist->next;
	}

	return arr;
}

static void rb_curl_easy_mark(void *ptr) {
	rb_curl_easy *rb_ch = ptr;

	rb_gc_mark(rb_ch->self);
	rb_gc_mark(rb_ch->multi);
	rb_gc_mark(rb_ch->thread);
	rb_gc_mark(rb_ch->write_data);
	rb_gc_mark(rb_ch->write_header_data);
	rb_gc_mark(rb_ch->read_data);
}

static void rb_curl_easy_free_lists(rb_curl_easy *rb_ch) {
	curl_slist_free_all(rb_ch->curl_httpheader_slist);
	curl_slist_free_all(rb_ch->curl_http200aliases_slist);
	curl_slist_free_all(rb_ch->curl_hosts_slist);
	curl_slist_free_all(rb_ch->curl_headers_slist);
	rb_ch->curl_httpheader_slist = NULL;
	rb_ch->curl_http200aliases_slist = NULL;
	rb_ch->curl_hosts_slist = NULL;
	rb_ch->curl_headers_slist = NULL;
}

/* Ends the libcurl session. The GC calls this too, so it must not touch other Ruby objects. */
static void rb_curl_easy_close(rb_curl_easy *rb_ch) {
	/* libcurl wants a handle taken off its multi handle before it is cleaned up */
	rb_curl_multi_unlink(rb_ch);

	rb_curl_closing++;
	if (rb_ch->ch) {
		curl_easy_cleanup(rb_ch->ch);
		rb_ch->ch = NULL;
	}
	if (rb_ch->cmh) {
		curl_multi_cleanup(rb_ch->cmh);
		rb_ch->cmh = NULL;
	}
	rb_curl_closing--;

	/* libcurl refers to the lists for as long as the handle lives, so they go last */
	rb_curl_easy_free_lists(rb_ch);
}

static void rb_curl_easy_free(void *ptr) {
	rb_curl_easy_close(ptr);
	xfree(ptr);
}

static size_t rb_curl_easy_memsize(const void *ptr) {
	return sizeof(rb_curl_easy);
}

static const rb_data_type_t rb_curl_easy_type = {
	"Curl::Easy",
	{ rb_curl_easy_mark, rb_curl_easy_free, rb_curl_easy_memsize, },
};

rb_curl_easy *rb_curl_easy_get(VALUE easy) {
	rb_curl_easy *rb_ch;

	TypedData_Get_Struct(easy, rb_curl_easy, &rb_curl_easy_type, rb_ch);

	return rb_ch;
}

/* The thread that has a transfer running on this handle, or nil. */
VALUE rb_curl_easy_busy_thread(rb_curl_easy *rb_ch) {
	if (NIL_P(rb_ch->multi))
		return rb_ch->thread;

	return rb_curl_multi_get(rb_ch->multi)->thread;
}

/*
 * For the calls that change what a transfer works with. libcurl keeps using
 * the body, the lists, the URL and the callbacks it was given until a transfer
 * is over, so they have to stay as they are from its start to its end: not
 * only another thread, a callback of the transfer is turned away as well, and
 * so is anyone while a transfer that Multi#perform began is still unfinished.
 */
static void rb_curl_easy_check_changeable(rb_curl_easy *rb_ch) {
	rb_curl_check_usable(rb_curl_easy_busy_thread(rb_ch), 1);
	if (rb_ch->in_transfer)
		rb_raise(rb_eRuntimeError, "can't be called while the transfer of the handle is under way");
}

/*
 * Converting a value can run Ruby code (#to_int, #to_str), and that code can
 * do anything: clean the handle up, or let another thread begin a transfer on
 * it. So a value is converted first, the handle is looked at again here, and
 * no Ruby code runs between this and the call into libcurl. For a handle that
 * has been cleaned up this gives NULL, which libcurl answers with an error.
 */
static CURL *rb_curl_easy_handle_to_change(rb_curl_easy *rb_ch) {
	rb_curl_easy_check_changeable(rb_ch);

	return rb_ch->ch;
}

static size_t rb_curl_read_nothing(char *buffer, size_t size, size_t nmemb, void *userdata);

/* What a libcurl session of ours starts with, and gets back from curl_easy_reset(). */
static void rb_curl_easy_set_defaults(rb_curl_easy *rb_ch) {
	/* lets Multi#info_read find the Ruby object of a libcurl handle; setopt keeps PRIVATE to itself */
	curl_easy_setopt(rb_ch->ch, CURLOPT_PRIVATE, (void *)rb_ch);
	curl_easy_setopt(rb_ch->ch, CURLOPT_READFUNCTION, rb_curl_read_nothing);
#if LIBCURL_VERSION_NUM >= 0x075700 /* Available since 7.87.0 */
	/*
	 * libcurl calls are made with the GVL held. Without this, ending a transfer
	 * that is still waiting for a name to resolve waits for the resolver too,
	 * and every Ruby thread waits with it.
	 */
	curl_easy_setopt(rb_ch->ch, CURLOPT_QUICK_EXIT, 1L);
#endif
}

/* Forgets what setopt has been told. The handle itself and what it is attached to stay. */
static void rb_curl_zero_state(rb_curl_easy *rb_ch) {
	rb_ch->write_function = 0;
	rb_ch->write_header_function = 0;
	rb_ch->read_function = 0;
	rb_ch->write_data = Qnil;
	rb_ch->write_header_data = Qnil;
	rb_ch->read_data = Qnil;
	rb_ch->maxconnects = RB_CURL_DEFAULT_MAXCONNECTS;
}

static VALUE rb_curl_easy_allocate(VALUE klass) {
	rb_curl_easy *rb_ch;
	VALUE self;

	self = TypedData_Make_Struct(klass, rb_curl_easy, &rb_curl_easy_type, rb_ch);
	rb_ch->self = self;
	rb_ch->multi = Qnil;
	rb_ch->thread = Qnil;
	rb_curl_zero_state(rb_ch);

	return self;
}

typedef struct {
	rb_curl_easy *rb_ch;
	ID function;
	VALUE data;
	char *buffer;
	size_t size;
	size_t nmemb;
	size_t result;
} rb_curl_callback;

/* Calls the Ruby method with buf wrapped in a StringIO, the way libcurl would call a C function. */
static size_t rb_curl_callback_call(rb_curl_callback *cb, VALUE buf, const char *mode) {
	VALUE ret_val, buf_io;

	buf_io = rb_funcall(cStringIO, id_new, 2, buf, rb_str_new_cstr(mode));
	ret_val = rb_funcall(cb->rb_ch->self, cb->function, 4, buf_io, SIZET2NUM(cb->size), SIZET2NUM(cb->nmemb), cb->data);
	rb_funcall(buf_io, id_close, 0);

	return NUM2SIZET(ret_val);
}

static VALUE rb_curl_write_body(VALUE ptr) {
	rb_curl_callback *cb = (rb_curl_callback *)ptr;

	cb->result = rb_curl_callback_call(cb, rb_str_new(cb->buffer, cb->size * cb->nmemb), "rb");

	/* there is no way to unpause a transfer, so pausing one would hang it for good */
	if (cb->result == CURL_WRITEFUNC_PAUSE)
		cb->result = CURL_WRITEFUNC_ERROR;

	return Qnil;
}

static VALUE rb_curl_read_body(VALUE ptr) {
	rb_curl_callback *cb = (rb_curl_callback *)ptr;
	VALUE buf = rb_str_new(NULL, 0);
	size_t len, room = cb->size * cb->nmemb;

	len = rb_curl_callback_call(cb, buf, "wb");

	/* there is no way to unpause a transfer, so pausing one would hang it for good */
	if (len == CURL_READFUNC_PAUSE)
		len = CURL_READFUNC_ABORT;

	if (len != CURL_READFUNC_ABORT) {
		if (len > room)
			rb_raise(rb_eRangeError, "read callback returned %"PRIuSIZE" bytes, libcurl has room for %"PRIuSIZE, len, room);
		if (len > (size_t)RSTRING_LEN(buf))
			rb_raise(rb_eRangeError, "read callback returned %"PRIuSIZE" bytes, but wrote %ld", len, RSTRING_LEN(buf));
		memcpy(cb->buffer, RSTRING_PTR(buf), len);
	}
	cb->result = len;
	RB_GC_GUARD(buf);

	return Qnil;
}

/* Where a failing callback leaves its rb_protect() state: with whoever is running perform. */
static int *rb_curl_easy_cb_state(rb_curl_easy *rb_ch) {
	if (NIL_P(rb_ch->multi))
		return &rb_ch->cb_state;

	return &rb_curl_multi_get(rb_ch->multi)->cb_state;
}

/*
 * Runs a callback so that nothing unwinds through libcurl's frames. Whatever
 * leaves the Ruby method (an exception, a throw, ...) is caught, the transfer
 * is aborted with `abort`, and perform passes it on once libcurl has returned.
 * No Ruby code may run in between, so the callbacks still to come are skipped.
 */
static size_t rb_curl_callback_run(rb_curl_callback *cb, VALUE (*body)(VALUE), size_t abort) {
	int *state;

	if (rb_curl_closing || !cb->function)
		return abort;

	state = rb_curl_easy_cb_state(cb->rb_ch);
	if (*state)
		return abort;

	rb_protect(body, (VALUE)cb, state);

	return *state ? abort : cb->result;
}

static size_t rb_curl_write(char *buffer, size_t size, size_t nmemb, void *userdata) {
	rb_curl_easy *rb_ch = userdata;
	rb_curl_callback cb = { rb_ch, rb_ch->write_function, rb_ch->write_data, buffer, size, nmemb, 0 };

	return rb_curl_callback_run(&cb, rb_curl_write_body, CURL_WRITEFUNC_ERROR);
}

static size_t rb_curl_write_header(char *buffer, size_t size, size_t nmemb, void *userdata) {
	rb_curl_easy *rb_ch = userdata;
	/* with HEADERDATA but no HEADERFUNCTION, libcurl hands the headers to the write function */
	ID function = rb_ch->write_header_function ? rb_ch->write_header_function : rb_ch->write_function;
	rb_curl_callback cb = { rb_ch, function, rb_ch->write_header_data, buffer, size, nmemb, 0 };

	return rb_curl_callback_run(&cb, rb_curl_write_body, CURL_WRITEFUNC_ERROR);
}

static size_t rb_curl_read(char *buffer, size_t size, size_t nmemb, void *userdata) {
	rb_curl_easy *rb_ch = userdata;
	rb_curl_callback cb = { rb_ch, rb_ch->read_function, rb_ch->read_data, buffer, size, nmemb, 0 };

	return rb_curl_callback_run(&cb, rb_curl_read_body, CURL_READFUNC_ABORT);
}

/*
 * What an upload reads when no READFUNCTION is set: nothing. libcurl's own
 * default reads the standard input of the process, which blocks with the GVL
 * held and cannot be interrupted.
 */
static size_t rb_curl_read_nothing(char *buffer, size_t size, size_t nmemb, void *userdata) {
	return 0;
}

/*
 * Points libcurl at the C callbacks above for the Ruby methods that are set,
 * and back at its defaults for the rest. The *DATA options only ever hold a
 * Ruby object: libcurl's default functions would take it for a FILE pointer.
 */
static CURLcode rb_curl_easy_sync_callbacks(rb_curl_easy *rb_ch) {
	int write = rb_ch->write_function != 0;
	int header = rb_ch->write_header_function != 0 || (write && !NIL_P(rb_ch->write_header_data));
	int read = rb_ch->read_function != 0;
	curl_write_callback write_cb = write ? rb_curl_write : NULL;
	curl_write_callback header_cb = header ? rb_curl_write_header : NULL;
	curl_read_callback read_cb = read ? rb_curl_read : rb_curl_read_nothing;
	CURLcode c_err_code;

	c_err_code = curl_easy_setopt(rb_ch->ch, CURLOPT_WRITEFUNCTION, write_cb);
	if (c_err_code == CURLE_OK)
		c_err_code = curl_easy_setopt(rb_ch->ch, CURLOPT_WRITEDATA, write ? (void *)rb_ch : (void *)stdout);
	if (c_err_code == CURLE_OK)
		c_err_code = curl_easy_setopt(rb_ch->ch, CURLOPT_HEADERFUNCTION, header_cb);
	if (c_err_code == CURLE_OK)
		c_err_code = curl_easy_setopt(rb_ch->ch, CURLOPT_HEADERDATA, header ? (void *)rb_ch : NULL);
	if (c_err_code == CURLE_OK)
		c_err_code = curl_easy_setopt(rb_ch->ch, CURLOPT_READFUNCTION, read_cb);
	if (c_err_code == CURLE_OK)
		c_err_code = curl_easy_setopt(rb_ch->ch, CURLOPT_READDATA, read ? (void *)rb_ch : NULL);

	return c_err_code;
}

static void rb_curl_easy_set_callback(rb_curl_easy *rb_ch, long option, VALUE val) {
	switch (option) {
		case CURLOPT_WRITEFUNCTION:
			rb_ch->write_function = NIL_P(val) ? 0 : rb_to_id(val);
			break;
		case CURLOPT_WRITEDATA:
			rb_ch->write_data = val;
			break;
		case CURLOPT_HEADERFUNCTION:
			rb_ch->write_header_function = NIL_P(val) ? 0 : rb_to_id(val);
			break;
		case CURLOPT_HEADERDATA:
			rb_ch->write_header_data = val;
			break;
		case CURLOPT_READFUNCTION:
			rb_ch->read_function = NIL_P(val) ? 0 : rb_to_id(val);
			break;
		case CURLOPT_READDATA:
			rb_ch->read_data = val;
			break;
	}
}

/*
 * libcurl keeps the pointer to a list it is given, so the old list can only
 * go once libcurl has taken the new one.
 */
static CURLcode rb_curl_easy_set_slist(rb_curl_easy *rb_ch, long option, struct curl_slist **current, VALUE arr) {
	VALUE strs = rb_array_to_strings(arr);
	CURL *ch = rb_curl_easy_handle_to_change(rb_ch);
	struct curl_slist *slist = rb_strings_to_curl_slist(strs);
	CURLcode c_err_code;

	c_err_code = curl_easy_setopt(ch, option, slist);
	if (c_err_code == CURLE_OK) {
		curl_slist_free_all(*current);
		*current = slist;
	} else {
		curl_slist_free_all(slist);
	}
	RB_GC_GUARD(strs);

	return c_err_code;
}

/*
 * curl_easy_reset() does not make libcurl forget a RESOLVE list that no
 * transfer has read yet, so libcurl is told to before the lists are freed.
 */
static void rb_curl_easy_forget_lists(rb_curl_easy *rb_ch) {
	curl_easy_setopt(rb_ch->ch, CURLOPT_HTTPHEADER, NULL);
	curl_easy_setopt(rb_ch->ch, CURLOPT_HTTP200ALIASES, NULL);
#if LIBCURL_VERSION_NUM >= 0x071503 /* Available since 7.21.3 */
	curl_easy_setopt(rb_ch->ch, CURLOPT_RESOLVE, NULL);
#endif
#if LIBCURL_VERSION_NUM >= 0x072500 /* Available since 7.37.0 */
	curl_easy_setopt(rb_ch->ch, CURLOPT_PROXYHEADER, NULL);
#endif
}

static VALUE rb_curl_create_certinfo(struct curl_certinfo *curl_certinfo_chain) {
	int i;
	VALUE listcode = rb_ary_new();

	if (curl_certinfo_chain) {
		for (i = 0; i < curl_certinfo_chain->num_of_certs; i++) {
			struct curl_slist *slist;

			for (slist = curl_certinfo_chain->certinfo[i]; slist; slist = slist->next) {
				rb_ary_push(listcode, rb_str_new2(slist->data));
			}
		}
	}

	return listcode;
}

static VALUE rb_curl_easy_initialize(int argc, VALUE *argv, VALUE self) {
	VALUE url;
	rb_curl_easy *rb_ch;
	const char *c_url;

	rb_scan_args(argc, argv, "01", &url);

	/* first of all: this can run Ruby code */
	c_url = NIL_P(url) ? NULL : StringValueCStr(url);

	rb_ch = rb_curl_easy_get(self);

	if (rb_ch->ch)
		rb_raise(rb_eRuntimeError, "easy handle is already initialized");

	/* after a cleanup this starts a new session, which knows nothing of the old one's options */
	rb_curl_zero_state(rb_ch);
	rb_ch->ch = curl_easy_init();
	if (!rb_ch->ch) {
		rb_raise(rb_eRuntimeError, "Failed to initialize easy handle");
	}
	rb_curl_easy_set_defaults(rb_ch);

	if (c_url)
		curl_easy_setopt(rb_ch->ch, CURLOPT_URL, c_url);
	RB_GC_GUARD(url);

	return self;
}

static VALUE rb_curl_easy_getinfo(VALUE self, VALUE info) {
	CURLcode c_err_code;
	rb_curl_easy *rb_ch = rb_curl_easy_get(self);
	VALUE info_val = Qnil, ret_val = rb_ary_new();
	long information = NUM2LONG(info);

	char *s_var;
	long l_var;
	double d_var;
	struct curl_slist *curl_list_var = NULL;
	struct curl_certinfo *curl_certinfo_chain = NULL;

	rb_curl_check_usable(rb_curl_easy_busy_thread(rb_ch), 0);

	if (!rb_ch->ch) {
		rb_ary_push(ret_val, Qnil);
		rb_ary_push(ret_val, LONG2NUM(CURLE_BAD_FUNCTION_ARGUMENT));
		return ret_val;
	}

	switch (information) {
		/* pointer to a char pointer */
#if LIBCURL_VERSION_NUM >= 0x071202 /* Curl::Info constants (Available since 7.18.2) */
		case CURLINFO_REDIRECT_URL:
#endif
#if LIBCURL_VERSION_NUM >= 0x071300 /* Curl::Info constants (Available since 7.19.0) */
		case CURLINFO_PRIMARY_IP:
#endif
		case CURLINFO_CONTENT_TYPE:
#if LIBCURL_VERSION_NUM >= 0x071500 /* Curl::Info constants (Available since 7.21.0) */
		case CURLINFO_LOCAL_IP:
#endif
#if LIBCURL_VERSION_NUM >= 0x073400 /* Curl::Info constants (Available since 7.52.0) */
		case CURLINFO_SCHEME:
#endif
		case CURLINFO_EFFECTIVE_URL:
			c_err_code = curl_easy_getinfo(rb_ch->ch, information, &s_var);
			/* libcurl answers NULL when it has nothing to tell, e.g. no Content-Type */
			if (c_err_code == CURLE_OK && s_var)
				info_val = rb_str_new2(s_var);
			break;
		/* pointer to a long */
#if LIBCURL_VERSION_NUM >= 0x071500 /* Curl::Info constants (Available since 7.21.0) */
		case CURLINFO_LOCAL_PORT:
		case CURLINFO_PRIMARY_PORT:
#endif
#if LIBCURL_VERSION_NUM >= 0x073200 /* Curl::Info constants (Available since 7.50.0) */
		case CURLINFO_HTTP_VERSION:
#endif
#if LIBCURL_VERSION_NUM >= 0x073400 /* Curl::Info constants (Available since 7.52.0) */
		case CURLINFO_PROTOCOL:
		case CURLINFO_PROXY_SSL_VERIFYRESULT:
#endif
		case CURLINFO_RESPONSE_CODE:
		case CURLINFO_HTTP_CONNECTCODE:
		case CURLINFO_FILETIME:
		case CURLINFO_REDIRECT_COUNT:
		case CURLINFO_HEADER_SIZE:
		case CURLINFO_REQUEST_SIZE:
		case CURLINFO_SSL_VERIFYRESULT:
		case CURLINFO_HTTPAUTH_AVAIL:
		case CURLINFO_PROXYAUTH_AVAIL:
		case CURLINFO_OS_ERRNO:
		case CURLINFO_NUM_CONNECTS:
		case CURLINFO_LASTSOCKET:
			c_err_code = curl_easy_getinfo(rb_ch->ch, information, &l_var);
			if (c_err_code == CURLE_OK)
				info_val = LONG2NUM(l_var);
			break;
		/* pointer to a double */
		case CURLINFO_TOTAL_TIME:
		case CURLINFO_NAMELOOKUP_TIME:
		case CURLINFO_CONNECT_TIME:
		case CURLINFO_PRETRANSFER_TIME:
		case CURLINFO_STARTTRANSFER_TIME:
		case CURLINFO_REDIRECT_TIME:
		case CURLINFO_SIZE_UPLOAD:
		case CURLINFO_SIZE_DOWNLOAD:
		case CURLINFO_SPEED_UPLOAD:
		case CURLINFO_SPEED_DOWNLOAD:
		case CURLINFO_CONTENT_LENGTH_DOWNLOAD:
		case CURLINFO_CONTENT_LENGTH_UPLOAD:
			c_err_code = curl_easy_getinfo(rb_ch->ch, information, &d_var);
			if (c_err_code == CURLE_OK)
				info_val = DBL2NUM(d_var);
			break;
		/*  pointer to a 'struct curl_certinfo *' */
#if LIBCURL_VERSION_NUM >= 0x071301 /* Curl::Info constants (Available since 7.19.1) */
		case CURLINFO_CERTINFO:
			c_err_code = curl_easy_getinfo(rb_ch->ch, information, &curl_certinfo_chain);
			if (c_err_code == CURLE_OK)
				info_val = rb_curl_create_certinfo(curl_certinfo_chain);
			break;
#endif
		/* address of a 'struct curl_slist *' */
		case CURLINFO_SSL_ENGINES:
		case CURLINFO_COOKIELIST:
			c_err_code = curl_easy_getinfo(rb_ch->ch, information, &curl_list_var);
			if (c_err_code == CURLE_OK) {
				info_val = curl_slist_to_rb_array(curl_list_var);
				curl_slist_free_all(curl_list_var);
			}
			break;
		default:
			rb_raise(rb_eTypeError, "Unsupported information.");
	}
	rb_ary_push(ret_val, info_val);
	rb_ary_push(ret_val, LONG2NUM(c_err_code));

	return ret_val;
}


static VALUE rb_curl_easy_setopt(VALUE self, VALUE opt, VALUE val) {
	CURLcode c_err_code;
	rb_curl_easy *rb_ch = rb_curl_easy_get(self);
	long option = NUM2LONG(opt);
	long l_val;
	curl_off_t o_val;
	const char *s_val;
	CURL *ch;

	rb_curl_easy_check_changeable(rb_ch);

	if (!rb_ch->ch)
		return LONG2NUM(CURLE_BAD_FUNCTION_ARGUMENT);

	switch (option) {
		case CURLOPT_TIMEOUT:
		case CURLOPT_FOLLOWLOCATION:
		case CURLOPT_MAXREDIRS:
		case CURLOPT_POST:
		case CURLOPT_PUT:
		case CURLOPT_HTTPGET:
		case CURLOPT_UPLOAD:
		case CURLOPT_VERBOSE:
#if LIBCURL_VERSION_NUM >= 0x070b02 /* Available since 7.11.2 */
		case CURLOPT_TCP_NODELAY:
#endif
#if LIBCURL_VERSION_NUM >= 0x070e01 /* Available since 7.14.1 */
		case CURLOPT_IGNORE_CONTENT_LENGTH:
#endif
#if LIBCURL_VERSION_NUM >= 0x070f02 /* Available since 7.15.2 */
		case CURLOPT_CONNECT_ONLY:
		case CURLOPT_LOCALPORT:
#endif
#if LIBCURL_VERSION_NUM >= 0x071000 /* Available since 7.16.0 */
		case CURLOPT_SSL_SESSIONID_CACHE:
#endif
#if LIBCURL_VERSION_NUM >= 0x071002 /* Available since 7.16.2 */
		case CURLOPT_CONNECTTIMEOUT_MS:
		case CURLOPT_HTTP_CONTENT_DECODING:
		case CURLOPT_HTTP_TRANSFER_DECODING:
		case CURLOPT_TIMEOUT_MS:
#endif
#if LIBCURL_VERSION_NUM >= 0x071300 /* Available since 7.19.0 */
		case CURLOPT_ADDRESS_SCOPE:
#endif
#if LIBCURL_VERSION_NUM >= 0x071301 /* Available since 7.19.1 */
		case CURLOPT_CERTINFO:
		case CURLOPT_POSTREDIR:
#endif
#if LIBCURL_VERSION_NUM >= 0x071600 /* Available since 7.22.0 */
		case CURLOPT_GSSAPI_DELEGATION:
#endif
#if LIBCURL_VERSION_NUM >= 0x072a00 /* Available since 7.42.0 */
		case CURLOPT_PATH_AS_IS:
#endif
#if LIBCURL_VERSION_NUM >= 0x072b00 /* Available since 7.43.0 */
		case CURLOPT_PIPEWAIT:
#endif
#if LIBCURL_VERSION_NUM >= 0x070a06 /* Available since 7.10.6 */
		case CURLOPT_HTTPAUTH:
#endif
#if LIBCURL_VERSION_NUM >= 0x070a07 /* Available since 7.10.7 */
		case CURLOPT_PROXYAUTH:
#endif
#if LIBCURL_VERSION_NUM >= 0x070a08 /* Available since 7.10.8 */
		case CURLOPT_IPRESOLVE:
		case CURLOPT_MAXFILESIZE:
#endif
		case CURLOPT_AUTOREFERER:
		case CURLOPT_BUFFERSIZE:
		case CURLOPT_CONNECTTIMEOUT:
		case CURLOPT_COOKIESESSION:
		case CURLOPT_CRLF:
		case CURLOPT_DNS_CACHE_TIMEOUT:
		case CURLOPT_DNS_USE_GLOBAL_CACHE:
		case CURLOPT_FAILONERROR:
		case CURLOPT_FILETIME:
		case CURLOPT_FORBID_REUSE:
		case CURLOPT_FRESH_CONNECT:
		case CURLOPT_HEADER:
		case CURLOPT_HTTPPROXYTUNNEL:
		case CURLOPT_HTTP_VERSION:
		case CURLOPT_INFILESIZE:
		case CURLOPT_LOW_SPEED_LIMIT:
		case CURLOPT_LOW_SPEED_TIME:
		case CURLOPT_NETRC:
		case CURLOPT_NOBODY:
		case CURLOPT_NOPROGRESS:
		case CURLOPT_NOSIGNAL:
		case CURLOPT_PORT:
		case CURLOPT_PROXYPORT:
		case CURLOPT_PROXYTYPE:
		case CURLOPT_RESUME_FROM:
		case CURLOPT_SSLENGINE_DEFAULT:
		case CURLOPT_SSLVERSION:
		case CURLOPT_SSL_VERIFYHOST:
		case CURLOPT_SSL_VERIFYPEER:
		case CURLOPT_TIMECONDITION:
		case CURLOPT_TIMEVALUE:
		case CURLOPT_TRANSFERTEXT:
		case CURLOPT_UNRESTRICTED_AUTH:
#if LIBCURL_VERSION_NUM >= 0x071304 /* Available since 7.19.4 */
		case CURLOPT_PROTOCOLS:
		case CURLOPT_REDIR_PROTOCOLS:
		case CURLOPT_SOCKS5_GSSAPI_NEC:
#endif
#if LIBCURL_VERSION_NUM >= 0x075700 /* Available since 7.87.0 */
		case CURLOPT_QUICK_EXIT:
#endif
			l_val = NUM2LONG(val);
			c_err_code = curl_easy_setopt(rb_curl_easy_handle_to_change(rb_ch), option, l_val);
			break;
		case CURLOPT_MAXCONNECTS:
			l_val = NUM2LONG(val);
			c_err_code = curl_easy_setopt(rb_curl_easy_handle_to_change(rb_ch), option, l_val);
			if (c_err_code == CURLE_OK)
				rb_ch->maxconnects = l_val;
			break;
		case CURLOPT_URL:
#if LIBCURL_VERSION_NUM >= 0x071301 /* Available since 7.19.1 */
		case CURLOPT_PASSWORD:
		case CURLOPT_USERNAME:
#endif
#if LIBCURL_VERSION_NUM >= 0x071304 /* Available since 7.19.4 */
		case CURLOPT_SOCKS5_GSSAPI_SERVICE:
#endif
		case CURLOPT_CAINFO:
		case CURLOPT_SSLCERTTYPE:
		case CURLOPT_SSLKEYTYPE:
			s_val = StringValueCStr(val);
			c_err_code = curl_easy_setopt(rb_curl_easy_handle_to_change(rb_ch), option, s_val);
			break;
		case CURLOPT_POSTFIELDS:
			/*
			 * Unlike the other strings, libcurl does not copy this one unless
			 * asked to, and the Ruby string may be long gone by perform.
			 */
			if (!NIL_P(val))
				StringValue(val);
			ch = rb_curl_easy_handle_to_change(rb_ch);
			if (NIL_P(val)) {
				c_err_code = curl_easy_setopt(ch, CURLOPT_POSTFIELDS, NULL);
				if (c_err_code == CURLE_OK)
					c_err_code = curl_easy_setopt(ch, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)-1);
			} else {
				c_err_code = curl_easy_setopt(ch, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)RSTRING_LEN(val));
				if (c_err_code == CURLE_OK)
					c_err_code = curl_easy_setopt(ch, CURLOPT_COPYPOSTFIELDS, RSTRING_PTR(val));
			}
			break;
		case CURLOPT_USERAGENT:
		case CURLOPT_USERPWD:
#if LIBCURL_VERSION_NUM >= 0x070b00 /* Available since 7.11.0 */
		case CURLOPT_NETRC_FILE:
#endif
#if LIBCURL_VERSION_NUM >= 0x070e01 /* Available since 7.14.1 */
		case CURLOPT_COOKIELIST:
#endif
#if LIBCURL_VERSION_NUM >= 0x071004 /* Available since 7.16.4 */
		case CURLOPT_KRBLEVEL:
#endif
#if LIBCURL_VERSION_NUM >= 0x071300 /* Available since 7.19.0 */
		case CURLOPT_CRLFILE:
		case CURLOPT_ISSUERCERT:
		case CURLOPT_KEYPASSWD:
#endif
#if LIBCURL_VERSION_NUM >= 0x071304 /* Available since 7.19.4 */
		case CURLOPT_NOPROXY:
#endif
#if LIBCURL_VERSION_NUM >= 0x071504 /* Available since 7.21.4 */
		case CURLOPT_TLSAUTH_PASSWORD:
		case CURLOPT_TLSAUTH_TYPE:
		case CURLOPT_TLSAUTH_USERNAME:
#endif
#if LIBCURL_VERSION_NUM >= 0x072800 /* Available since 7.40.0 */
		case CURLOPT_UNIX_SOCKET_PATH:
#endif
		case CURLOPT_CAPATH:
		case CURLOPT_COOKIE:
		case CURLOPT_COOKIEFILE:
		case CURLOPT_COOKIEJAR:
		case CURLOPT_CUSTOMREQUEST:
		case CURLOPT_EGDSOCKET:
		case CURLOPT_ENCODING:
		case CURLOPT_INTERFACE:
		case CURLOPT_PROXY:
		case CURLOPT_PROXYUSERPWD:
		case CURLOPT_RANDOM_FILE:
		case CURLOPT_RANGE:
		case CURLOPT_REFERER:
		case CURLOPT_SSLCERT:
		case CURLOPT_SSLENGINE:
		case CURLOPT_SSLKEY:
		case CURLOPT_SSL_CIPHER_LIST:
			s_val = NIL_P(val) ? NULL : StringValueCStr(val);
			c_err_code = curl_easy_setopt(rb_curl_easy_handle_to_change(rb_ch), option, s_val);
			break;
		case CURLOPT_WRITEFUNCTION:
		case CURLOPT_HEADERFUNCTION:
		case CURLOPT_READFUNCTION:
			/* a name is converted here, where that may still run Ruby code */
			if (!NIL_P(val))
				val = ID2SYM(rb_to_id(val));
			rb_curl_easy_check_changeable(rb_ch);
			rb_curl_easy_set_callback(rb_ch, option, val);
			c_err_code = rb_curl_easy_sync_callbacks(rb_ch);
			break;
		case CURLOPT_WRITEDATA:
		case CURLOPT_HEADERDATA:
		case CURLOPT_READDATA:
			rb_curl_easy_set_callback(rb_ch, option, val);
			c_err_code = rb_curl_easy_sync_callbacks(rb_ch);
			break;
#if LIBCURL_VERSION_NUM >= 0x070f05 /* Available since 7.15.5 */
		case CURLOPT_MAX_RECV_SPEED_LARGE:
		case CURLOPT_MAX_SEND_SPEED_LARGE:
			o_val = (curl_off_t)NUM2LL(val);
			c_err_code = curl_easy_setopt(rb_curl_easy_handle_to_change(rb_ch), option, o_val);
			break;
#endif
		case CURLOPT_HTTP200ALIASES:
			c_err_code = rb_curl_easy_set_slist(rb_ch, option, &rb_ch->curl_http200aliases_slist, val);
			break;
		case CURLOPT_HTTPHEADER:
			c_err_code = rb_curl_easy_set_slist(rb_ch, option, &rb_ch->curl_httpheader_slist, val);
			break;
#if LIBCURL_VERSION_NUM >= 0x071503 /* Available since 7.21.3 */
		case CURLOPT_RESOLVE:
			c_err_code = rb_curl_easy_set_slist(rb_ch, option, &rb_ch->curl_hosts_slist, val);
			break;
#endif
#if LIBCURL_VERSION_NUM >= 0x072500 /* Available since 7.37.0 */
		case CURLOPT_PROXYHEADER:
			c_err_code = rb_curl_easy_set_slist(rb_ch, option, &rb_ch->curl_headers_slist, val);
			break;
#endif
		default:
			rb_raise(rb_eTypeError, "Unsupported option.");
	}

	RB_GC_GUARD(val);

	return LONG2NUM(c_err_code);
}

static VALUE rb_curl_easy_perform_body(VALUE ptr) {
	rb_curl_easy *rb_ch = (rb_curl_easy *)ptr;
	CURLcode c_err_code = CURLE_OK;
	CURLMcode cm_err_code;
	CURLMsg *msg;
	int running_handles = 0, msgs_in_queue;

	do {
		cm_err_code = curl_multi_perform(rb_ch->cmh, &running_handles);
		rb_curl_reraise(&rb_ch->cb_state);
		if (cm_err_code == CURLM_OK && running_handles)
			cm_err_code = rb_curl_multi_wait(rb_ch->cmh);
	} while (cm_err_code == CURLM_OK && running_handles);

	if (cm_err_code != CURLM_OK)
		return LONG2NUM(cm_err_code == CURLM_OUT_OF_MEMORY ? CURLE_OUT_OF_MEMORY : CURLE_BAD_FUNCTION_ARGUMENT);

	while ((msg = curl_multi_info_read(rb_ch->cmh, &msgs_in_queue))) {
		if (msg->msg == CURLMSG_DONE && msg->easy_handle == rb_ch->ch)
			c_err_code = msg->data.result;
	}

	return LONG2NUM(c_err_code);
}

static VALUE rb_curl_easy_perform_ensure(VALUE ptr) {
	rb_curl_easy *rb_ch = (rb_curl_easy *)ptr;

	rb_curl_closing++;
	curl_multi_remove_handle(rb_ch->cmh, rb_ch->ch);
	rb_curl_closing--;
	rb_ch->thread = Qnil;

	return Qnil;
}

/*
 * This is what curl_easy_perform() does, done here: the transfer runs on a
 * multi handle that belongs to this handle alone. That way the wait for the
 * network can let go of the GVL and be interrupted, while libcurl itself, and
 * so every callback, only ever runs with the GVL held.
 */
static VALUE rb_curl_easy_perform(VALUE self) {
	rb_curl_easy *rb_ch = rb_curl_easy_get(self);
	CURLMcode cm_err_code;

	rb_curl_check_usable(rb_curl_easy_busy_thread(rb_ch), 1);

	if (!rb_ch->ch)
		return LONG2NUM(CURLE_BAD_FUNCTION_ARGUMENT);

	if (!rb_ch->cmh) {
		rb_ch->cmh = curl_multi_init();
		if (!rb_ch->cmh)
			return LONG2NUM(CURLE_OUT_OF_MEMORY);
	}
	curl_multi_setopt(rb_ch->cmh, CURLMOPT_MAXCONNECTS, rb_ch->maxconnects);

	/* fails for a handle that is attached to a Curl::Multi */
	cm_err_code = curl_multi_add_handle(rb_ch->cmh, rb_ch->ch);
	if (cm_err_code != CURLM_OK)
		return LONG2NUM(cm_err_code == CURLM_OUT_OF_MEMORY ? CURLE_OUT_OF_MEMORY : CURLE_FAILED_INIT);

	rb_ch->thread = rb_thread_current();
	rb_ch->cb_state = 0;

	return rb_ensure(rb_curl_easy_perform_body, (VALUE)rb_ch, rb_curl_easy_perform_ensure, (VALUE)rb_ch);
}

static VALUE rb_curl_easy_cleanup(VALUE self) {
	rb_curl_easy *rb_ch = rb_curl_easy_get(self);

	rb_curl_check_usable(rb_curl_easy_busy_thread(rb_ch), 1);

	if (!NIL_P(rb_ch->multi))
		rb_curl_multi_detach(rb_ch);
	rb_curl_easy_close(rb_ch);

	return Qnil;
}

static VALUE rb_curl_easy_reset(VALUE self) {
	rb_curl_easy *rb_ch = rb_curl_easy_get(self);

	rb_curl_easy_check_changeable(rb_ch);

	if (rb_ch->ch) {
		rb_curl_easy_forget_lists(rb_ch);
		curl_easy_reset(rb_ch->ch);
		rb_curl_easy_set_defaults(rb_ch);
	}

	/* libcurl has let go of the lists and the callbacks, so they can go here as well */
	rb_curl_easy_free_lists(rb_ch);
	rb_curl_zero_state(rb_ch);

	return Qnil;
}

void Init_easy(void) {
	rb_require("stringio");
	cStringIO = rb_path2class("StringIO");
	rb_global_variable(&cStringIO);
	id_new = rb_intern("new");
	id_close = rb_intern("close");

	rb_cEasy = rb_define_class_under(rb_mCurl, "Easy", rb_cObject);
	rb_define_alloc_func(rb_cEasy, rb_curl_easy_allocate);
	rb_define_singleton_method(rb_cEasy, "strerror", rb_curl_easy_strerror, 1);
	rb_define_method(rb_cEasy, "initialize", rb_curl_easy_initialize, -1);
	rb_define_method(rb_cEasy, "setopt", rb_curl_easy_setopt, 2);
	rb_define_method(rb_cEasy, "getinfo", rb_curl_easy_getinfo, 1);
	rb_define_method(rb_cEasy, "perform", rb_curl_easy_perform, 0);
	rb_define_method(rb_cEasy, "cleanup", rb_curl_easy_cleanup, 0);
	rb_define_method(rb_cEasy, "reset", rb_curl_easy_reset, 0);
}

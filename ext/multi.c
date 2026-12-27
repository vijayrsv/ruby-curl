#include "curl.h"

#if LIBCURL_VERSION_NUM >= 0x074400 /* curl_multi_wakeup is available since 7.68.0 */
#define RB_CURL_WAIT_MS 1000
#else
/* nothing can end the wait early, so keep it short for Thread#kill, signals and the like */
#define RB_CURL_WAIT_MS 100
#endif

VALUE rb_cMulti;

static VALUE rb_curl_multi_strerror(VALUE self, VALUE errornum) {
	const char *error_str;

	error_str = curl_multi_strerror(NUM2LONG(errornum));

	return rb_str_new2(error_str);
}

static void rb_curl_multi_mark(void *ptr) {
	rb_curl_multi *rb_cmh = ptr;

	rb_gc_mark(rb_cmh->self);
	rb_gc_mark(rb_cmh->handles);
	rb_gc_mark(rb_cmh->thread);
}

/* Called by the GC, so it must not touch other Ruby objects. */
static void rb_curl_multi_free(void *ptr) {
	rb_curl_multi *rb_cmh = ptr;

	if (rb_cmh->cmh) {
		rb_curl_closing++;
		/* lets go of the easy handles that are still attached; they stay valid */
		curl_multi_cleanup(rb_cmh->cmh);
		rb_curl_closing--;
	}
	xfree(rb_cmh);
}

static size_t rb_curl_multi_memsize(const void *ptr) {
	return sizeof(rb_curl_multi);
}

static const rb_data_type_t rb_curl_multi_type = {
	"Curl::Multi",
	{ rb_curl_multi_mark, rb_curl_multi_free, rb_curl_multi_memsize, },
};

rb_curl_multi *rb_curl_multi_get(VALUE multi) {
	rb_curl_multi *rb_cmh;

	TypedData_Get_Struct(multi, rb_curl_multi, &rb_curl_multi_type, rb_cmh);

	return rb_cmh;
}

typedef struct {
	CURLM *cmh;
	CURLMcode cm_err_code;
	int numfds;
} rb_curl_multi_wait_args;

static void *rb_curl_multi_wait_without_gvl(void *ptr) {
	rb_curl_multi_wait_args *args = ptr;

#if LIBCURL_VERSION_NUM >= 0x074200 /* Available since 7.66.0 */
	args->cm_err_code = curl_multi_poll(args->cmh, NULL, 0, RB_CURL_WAIT_MS, &args->numfds);
#else
	args->cm_err_code = curl_multi_wait(args->cmh, NULL, 0, RB_CURL_WAIT_MS, &args->numfds);
#endif

	return NULL;
}

static void rb_curl_multi_wait_unblock(void *ptr) {
#if LIBCURL_VERSION_NUM >= 0x074400 /* Available since 7.68.0 */
	rb_curl_multi_wait_args *args = ptr;

	curl_multi_wakeup(args->cmh);
#endif
}

/*
 * Waits until one of the transfers has something to do. This is the only part
 * of a perform that runs without the GVL: libcurl calls nobody back from here.
 * An interrupt for the thread (Thread#kill, a signal, Timeout, ...) ends the
 * wait and is raised before this returns.
 */
CURLMcode rb_curl_multi_wait(CURLM *cmh) {
	rb_curl_multi_wait_args args = { cmh, CURLM_OK, 0 };

	rb_thread_call_without_gvl(rb_curl_multi_wait_without_gvl, &args, rb_curl_multi_wait_unblock, &args);

#if LIBCURL_VERSION_NUM < 0x074200
	/* curl_multi_wait returns at once when libcurl has no socket to wait on yet */
	if (args.cm_err_code == CURLM_OK && args.numfds == 0) {
		struct timeval tv = { 0, 10000 };

		rb_thread_wait_for(tv);
	}
#endif

	return args.cm_err_code;
}

/* Takes an attached easy handle off its multi handle. */
CURLMcode rb_curl_multi_detach(rb_curl_easy *rb_ch) {
	rb_curl_multi *rb_cmh = rb_curl_multi_get(rb_ch->multi);
	CURLMcode cm_err_code;

	rb_curl_closing++;
	cm_err_code = curl_multi_remove_handle(rb_cmh->cmh, rb_ch->ch);
	rb_curl_closing--;

	rb_hash_delete(rb_cmh->handles, rb_ch->self);
	rb_ch->multi = Qnil;

	return cm_err_code;
}

static VALUE rb_curl_multi_add_handle(VALUE self, VALUE easy) {
	CURLMcode cm_err_code;
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);
	rb_curl_easy *rb_ch = rb_curl_easy_get(easy);

	rb_curl_check_usable(rb_cmh->thread, 1);
	rb_curl_check_usable(rb_curl_easy_busy_thread(rb_ch), 1);

	cm_err_code = curl_multi_add_handle(rb_cmh->cmh, rb_ch->ch);
	if (cm_err_code == CURLM_OK) {
		/* the easy handle has to stay alive for as long as it is attached */
		rb_hash_aset(rb_cmh->handles, easy, Qtrue);
		rb_ch->multi = self;
	}

	return LONG2NUM(cm_err_code);
}

static VALUE rb_curl_multi_remove_handle(VALUE self, VALUE easy) {
	CURLMcode cm_err_code;
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);
	rb_curl_easy *rb_ch = rb_curl_easy_get(easy);

	rb_curl_check_usable(rb_cmh->thread, 1);
	rb_curl_check_usable(rb_curl_easy_busy_thread(rb_ch), 1);

	/*
	 * Only a handle of this multi goes to libcurl: older versions take a handle
	 * out of whichever multi it is in. The rest get libcurl's answer of today.
	 */
	if (rb_ch->multi == self)
		cm_err_code = rb_curl_multi_detach(rb_ch);
	else if (!rb_cmh->cmh)
		cm_err_code = CURLM_BAD_HANDLE;
	else if (!rb_ch->ch || !NIL_P(rb_ch->multi))
		cm_err_code = CURLM_BAD_EASY_HANDLE;
	else
		cm_err_code = CURLM_OK;

	return LONG2NUM(cm_err_code);
}

static int rb_curl_multi_forget_handle(VALUE easy, VALUE val, VALUE arg) {
	rb_curl_easy_get(easy)->multi = Qnil;

	return ST_CONTINUE;
}

static VALUE rb_curl_multi_cleanup(VALUE self) {
	CURLMcode cm_err_code;
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);

	rb_curl_check_usable(rb_cmh->thread, 1);

	rb_curl_closing++;
	cm_err_code = curl_multi_cleanup(rb_cmh->cmh);
	rb_curl_closing--;
	rb_cmh->cmh = NULL;

	if (!NIL_P(rb_cmh->handles)) {
		rb_hash_foreach(rb_cmh->handles, rb_curl_multi_forget_handle, Qnil);
		rb_hash_clear(rb_cmh->handles);
	}

	return LONG2NUM(cm_err_code);
}

static VALUE rb_curl_multi_setopt(VALUE self, VALUE opt, VALUE val) {
	CURLMcode cm_err_code;
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);
	long option = NUM2LONG(opt);

	rb_curl_check_usable(rb_cmh->thread, 0);

	switch (option) {
		case CURLMOPT_MAXCONNECTS:
		case CURLMOPT_PIPELINING:
			cm_err_code = curl_multi_setopt(rb_cmh->cmh, option, NUM2LONG(val));
			break;
		default:
			rb_raise(rb_eTypeError, "Unsupported option.");
	}

	return LONG2NUM(cm_err_code);
}

static VALUE rb_curl_multi_perform_body(VALUE ptr) {
	rb_curl_multi *rb_cmh = (rb_curl_multi *)ptr;
	CURLMcode cm_err_code;
	int running_handles = 0;

	do {
		cm_err_code = curl_multi_perform(rb_cmh->cmh, &running_handles);
		rb_curl_reraise(&rb_cmh->cb_state);
		if (cm_err_code == CURLM_OK && running_handles)
			cm_err_code = rb_curl_multi_wait(rb_cmh->cmh);
	} while (cm_err_code == CURLM_OK && running_handles);

	return LONG2NUM(cm_err_code);
}

static VALUE rb_curl_multi_perform_ensure(VALUE ptr) {
	rb_curl_multi *rb_cmh = (rb_curl_multi *)ptr;

	rb_cmh->thread = Qnil;

	return Qnil;
}

/* Runs the attached transfers until all of them are done. */
static VALUE rb_curl_multi_perform(VALUE self) {
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);

	rb_curl_check_usable(rb_cmh->thread, 1);

	rb_cmh->thread = rb_thread_current();
	rb_cmh->cb_state = 0;

	return rb_ensure(rb_curl_multi_perform_body, (VALUE)rb_cmh, rb_curl_multi_perform_ensure, (VALUE)rb_cmh);
}

/*
 * Reads the next message off the multi handle's queue: nil when there is none,
 * else [msg, easy, result, msgs_in_queue]. Curl::Msg::DONE is the only msg
 * libcurl has, and comes with the CURLcode of the easy handle's transfer.
 */
static VALUE rb_curl_multi_info_read(VALUE self) {
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);
	CURLMsg *curl_msg;
	CURLMSG msg;
	CURLcode result;
	char *private_data = NULL;
	int msgs_in_queue = 0;
	VALUE ret_val;

	rb_curl_check_usable(rb_cmh->thread, 0);

	curl_msg = curl_multi_info_read(rb_cmh->cmh, &msgs_in_queue);
	if (!curl_msg)
		return Qnil;

	/* libcurl only keeps the message until the next call on the multi handle */
	msg = curl_msg->msg;
	result = curl_msg->data.result;
	curl_easy_getinfo(curl_msg->easy_handle, CURLINFO_PRIVATE, &private_data);

	ret_val = rb_ary_new();
	rb_ary_push(ret_val, LONG2NUM(msg));
	rb_ary_push(ret_val, private_data ? ((rb_curl_easy *)private_data)->self : Qnil);
	rb_ary_push(ret_val, LONG2NUM(result));
	rb_ary_push(ret_val, INT2NUM(msgs_in_queue));

	return ret_val;
}

static VALUE rb_curl_multi_allocate(VALUE klass) {
	rb_curl_multi *rb_cmh;
	VALUE self;

	self = TypedData_Make_Struct(klass, rb_curl_multi, &rb_curl_multi_type, rb_cmh);
	rb_cmh->self = self;
	rb_cmh->handles = Qnil;
	rb_cmh->thread = Qnil;

	return self;
}

static VALUE rb_curl_multi_initialize(int argc, VALUE *argv, VALUE self) {
	rb_curl_multi *rb_cmh = rb_curl_multi_get(self);

	rb_cmh->cmh = curl_multi_init();
	if (!rb_cmh->cmh) {
		rb_raise(rb_eRuntimeError, "Failed to initialize multi handle");
	}

	rb_cmh->handles = rb_funcall(rb_hash_new(), rb_intern("compare_by_identity"), 0);

	return self;
}

void Init_multi(void) {
	rb_cMulti = rb_define_class_under(rb_mCurl, "Multi", rb_cObject);
	rb_define_alloc_func(rb_cMulti, rb_curl_multi_allocate);
	rb_define_singleton_method(rb_cMulti, "strerror", rb_curl_multi_strerror, 1);
	rb_define_method(rb_cMulti, "initialize", rb_curl_multi_initialize, -1);
	rb_define_method(rb_cMulti, "setopt", rb_curl_multi_setopt, 2);
	rb_define_method(rb_cMulti, "add_handle", rb_curl_multi_add_handle, 1);
	rb_define_method(rb_cMulti, "remove_handle", rb_curl_multi_remove_handle, 1);
	rb_define_method(rb_cMulti, "perform", rb_curl_multi_perform, 0);
	rb_define_method(rb_cMulti, "info_read", rb_curl_multi_info_read, 0);
	rb_define_method(rb_cMulti, "cleanup", rb_curl_multi_cleanup, 0);
}

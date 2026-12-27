#ifndef RUBY_CURL_EASY_H
#define RUBY_CURL_EASY_H

struct rb_curl_multi;

typedef struct rb_curl_easy {
	CURL *ch;
	CURLM *cmh;       /* multi handle of our own that drives Easy#perform */
	VALUE self;
	VALUE multi;      /* the Curl::Multi this handle is attached to, or nil */
	VALUE thread;     /* the thread running Easy#perform, or nil */
	int cb_state;     /* rb_protect() state of a callback that failed in Easy#perform */
	int in_transfer;  /* its multi has begun this handle's transfer and not seen the end of it */
	long maxconnects; /* CURLOPT_MAXCONNECTS, which cmh has to be told about */

	/*
	 * The same attachment once more, without Ruby objects: the free functions
	 * run when those may be gone, and still have to take the handle off its multi.
	 */
	struct rb_curl_multi *attached_to;
	struct rb_curl_easy *attached_next;
	struct rb_curl_easy *attached_prev;

	ID write_function;
	ID write_header_function;
	ID read_function;

	VALUE write_data;
	VALUE write_header_data;
	VALUE read_data;

	struct curl_slist *curl_httpheader_slist;
	struct curl_slist *curl_http200aliases_slist;
	struct curl_slist *curl_hosts_slist;
	struct curl_slist *curl_headers_slist;
} rb_curl_easy;

extern VALUE rb_cEasy;

rb_curl_easy *rb_curl_easy_get(VALUE easy);
VALUE rb_curl_easy_busy_thread(rb_curl_easy *rb_ch);

void Init_easy(void);

#endif

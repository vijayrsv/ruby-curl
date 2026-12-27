#ifndef RUBY_CURL_MULTI_H
#define RUBY_CURL_MULTI_H

typedef struct rb_curl_multi {
	CURLM *cmh;
	VALUE self;
	VALUE handles;  /* Hash whose keys are the attached Curl::Easy objects */
	VALUE thread;   /* the thread running Multi#perform, or nil */
	int cb_state;   /* rb_protect() state of a callback that failed in Multi#perform */
	rb_curl_easy *attached; /* the attached handles once more, as a list the free functions can walk */
} rb_curl_multi;

extern VALUE rb_cMulti;

rb_curl_multi *rb_curl_multi_get(VALUE multi);
CURLMcode rb_curl_multi_wait(CURLM *cmh);
CURLMcode rb_curl_multi_detach(rb_curl_easy *rb_ch);
CURLMcode rb_curl_multi_unlink(rb_curl_easy *rb_ch);

void Init_multi(void);

#endif

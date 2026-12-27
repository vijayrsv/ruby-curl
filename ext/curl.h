#ifndef RUBY_CURL_H
#define RUBY_CURL_H

/* The binding hands out libcurl's options as they are, the deprecated ones included. */
#ifndef CURL_DISABLE_DEPRECATION
#define CURL_DISABLE_DEPRECATION 1
#endif

#include <ruby.h>
#include <ruby/thread.h>
#include <curl/curl.h>

#include "easy.h"
#include "multi.h"

#define RB_DEFINE_M_CURL_CONST(name, curl_const_name) \
	rb_define_const(rb_mCurl, name, LONG2NUM(curl_const_name))

#define RB_DEFINE_M_OPT_CONST(name, curl_opt_name) \
	rb_define_const(rb_mOpt, name, LONG2NUM(curl_opt_name))

#define RB_DEFINE_M_MOPT_CONST(name, curl_mopt_name) \
	rb_define_const(rb_mMOpt, name, LONG2NUM(curl_mopt_name))

#define RB_DEFINE_M_MSG_CONST(name, curl_msg_name) \
	rb_define_const(rb_mMsg, name, LONG2NUM(curl_msg_name))

#define RB_DEFINE_M_INFO_CONST(name, curl_info_name) \
	rb_define_const(rb_mInfo, name, LONG2NUM(curl_info_name))

#define RB_DEFINE_M_PROXY_CONST(name, curl_proxy_name) \
	rb_define_const(rb_mProxy, name, LONG2NUM(curl_proxy_name))

#define RB_DEFINE_M_AUTH_CONST(name, curl_auth_name) \
	rb_define_const(rb_mAuth, name, LONG2NUM(curl_auth_name))

#define RB_DEFINE_M_PROTO_CONST(name, curl_proto_name) \
	rb_define_const(rb_mProto, name, LONG2NUM(curl_proto_name))

#define RB_DEFINE_M_ERROR_CONST(name, curl_error_name) \
	rb_define_const(rb_mError, name, LONG2NUM(curl_error_name))

extern VALUE rb_mCurl;

/*
 * Nonzero while a handle is being closed, possibly by the GC: libcurl may
 * still call back then, and those calls must not reach Ruby.
 */
extern int rb_curl_closing;

void rb_curl_check_usable(VALUE thread, int disruptive);
void rb_curl_reraise(int *state);

void Init_curl(void);

#endif

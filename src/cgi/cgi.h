/* cgi.h - CGI/1.1 request parsing and response writing.
 *
 * Apache starts api.cgi once per HTTP request (fork + exec) and passes the
 * request through environment variables (REQUEST_METHOD, PATH_INFO,
 * QUERY_STRING, HTTP_COOKIE, ...) and the body on stdin. Whatever the program
 * prints on stdout (headers, blank line, body) is sent back to the browser.
 */
#ifndef RS_CGI_H
#define RS_CGI_H

#include "../common/config.h"
#include "../common/db.h"
#include "../common/json.h"

#define MAX_PARAMS 64
#define MAX_BODY   (64 * 1024)

typedef struct {
    char *key;
    char *val;
} Param;

typedef struct {
    long long id;
    char      role[16];     /* "admin" or "customer" */
    char      name[101];
    char      email[191];
    char      token_hash[65];
} User;

typedef struct {
    const char *method;
    const char *path;       /* PATH_INFO, e.g. "/orders/12/pay" */
    const char *remote_ip;
    Param       params[MAX_PARAMS];
    int         nparams;
    char        session_token[129];
    long long   id;         /* numeric :id captured by route() */
    int         logged_in;
    User        user;
    Config      cfg;
    DB          db;
    char        extra_headers[1024];
    int         status;      /* HTTP status sent, recorded for the shared-memory stats */
} Req;

/* Fills req from the CGI environment. Returns 0, or an HTTP status on error. */
int cgi_parse(Req *req);

/* Looks up a form/query parameter; NULL if absent. */
const char *param(Req *req, const char *key);
/* Parameter with surrounding whitespace removed; "" if absent. */
const char *param_s(Req *req, const char *key);
/* Integer parameter; def if absent or not a number. */
long long param_int(Req *req, const char *key, long long def);

/* Matches METHOD + pattern like "/orders/:id/pay"; captures :id into req->id. */
int route(Req *req, const char *method, const char *pattern);

void add_header(Req *req, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Sends status + JSON body (w may be NULL for an empty {}). */
void send_json(Req *req, int status, JW *w);
/* Sends {"error": msg} with the given status. */
void send_error(Req *req, int status, const char *msg);
/* Sends {"ok": true, "message": msg}. */
void send_ok(Req *req, const char *msg);
/* Sends a raw body with a custom content type (used for CSV exports). */
void send_raw(Req *req, int status, const char *content_type, const char *body, size_t len);

#endif

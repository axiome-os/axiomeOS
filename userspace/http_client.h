#ifndef AXIOME_HTTP_CLIENT_H
#define AXIOME_HTTP_CLIENT_H

/* HTTP/1.0 GET: resolve `url` via DNS, connect over TCP, write the body to
   `outfile` (or stdout when NULL).  Prints the status line.  Returns 0 on
   success, -1 on failure. */
int http_fetch(const char *url, const char *outfile);

#endif

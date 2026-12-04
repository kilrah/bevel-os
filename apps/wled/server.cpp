// WLED's web server on the OS's (bevel.h http_*): each request the OS queued is turned into an
// AsyncWebServerRequest, run through WLED's handlers here on the main thread, and answered.
#include "Arduino.h"
#include "ESPAsyncWebServer.h"
#include "src/dependencies/network/Network.h"
#include "web_view.h"

#define WLED_HTTP_PORT 8080      // port 80 is the system's (remote screen and files)

// ---------------------------------------------------------------- parsing

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static String url_decode(const char *s, int n)
{
    String out;
    out.reserve(n);
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c == '+') c = ' ';
        else if (c == '%' && i + 2 < n && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
            c = (char)(hexval(s[i + 1]) * 16 + hexval(s[i + 2]));
            i += 2;
        }
        out += c;
    }
    return out;
}

static void parse_args(AsyncWebServerRequest *r, const char *s, int n, bool post)
{
    const char *end = s + n;
    while (s < end) {
        const char *amp = (const char *)memchr(s, '&', end - s);
        if (!amp) amp = end;
        const char *eq = (const char *)memchr(s, '=', amp - s);
        if (amp > s) {
            String name = url_decode(s, (eq ? eq : amp) - s);
            String value = eq ? url_decode(eq + 1, amp - eq - 1) : String();
            r->_params.push_back(new AsyncWebParameter(name, value, post));
        }
        s = amp + 1;
    }
}

static const uint8_t *find_bytes(const uint8_t *h, size_t hn, const char *needle, size_t nn)
{
    if (nn == 0 || hn < nn) return nullptr;
    for (size_t i = 0; i + nn <= hn; i++) if (h[i] == (uint8_t)needle[0] && !memcmp(h + i, needle, nn)) return h + i;
    return nullptr;
}

static String header_attr(const char *hdr, int n, const char *attr)
{
    String key = String(attr) + "=\"";
    const char *p = (const char *)find_bytes((const uint8_t *)hdr, n, key.c_str(), key.length());
    if (!p) return String();
    p += key.length();
    const char *q = (const char *)memchr(p, '"', hdr + n - p);
    return q ? String(p, q - p) : String();
}

// multipart/form-data: fields become parameters, files go to the handler's upload function
static void parse_multipart(AsyncWebServerRequest *r, AsyncWebHandler *h, const uint8_t *body, size_t len)
{
    int b = r->_ctype.indexOf("boundary=");
    if (b < 0) return;
    String delim = "--" + r->_ctype.substring(b + 9);
    if (delim.endsWith(";")) delim.remove(delim.length() - 1);
    const uint8_t *end = body + len;
    const uint8_t *p = find_bytes(body, len, delim.c_str(), delim.length());
    while (p) {
        p += delim.length();
        if (end - p >= 2 && p[0] == '-' && p[1] == '-') break;     // the closing delimiter
        if (end - p >= 2 && p[0] == '\r' && p[1] == '\n') p += 2;
        const uint8_t *hend = find_bytes(p, end - p, "\r\n\r\n", 4);
        if (!hend) break;
        String name = header_attr((const char *)p, hend - p, "name");
        String file = header_attr((const char *)p, hend - p, "filename");
        bool isFile = find_bytes(p, hend - p, "filename=", 9) != nullptr;
        const uint8_t *data = hend + 4;
        String sep = "\r\n" + delim;
        const uint8_t *next = find_bytes(data, end - data, sep.c_str(), sep.length());
        size_t dlen = (next ? next : end) - data;
        if (isFile) {
            r->_params.push_back(new AsyncWebParameter(name, file, true, true, dlen));
            h->handleUpload(r, file, 0, (uint8_t *)data, dlen, true);
        } else {
            r->_params.push_back(new AsyncWebParameter(name, String((const char *)data, dlen), true));
        }
        p = next ? next + 2 : nullptr;
    }
}

// ---------------------------------------------------------------- the request

AsyncWebServerRequest::AsyncWebServerRequest(const bv_http_req_t *r)
{
    switch (r->method) {
        case BV_HTTP_POST: _method = HTTP_POST; break;
        case BV_HTTP_DELETE: _method = HTTP_DELETE; break;
        case BV_HTTP_PUT: _method = HTTP_PUT; break;
        case BV_HTTP_PATCH: _method = HTTP_PATCH; break;
        case BV_HTTP_HEAD: _method = HTTP_HEAD; break;
        case BV_HTTP_OPTIONS: _method = HTTP_OPTIONS; break;
        default: _method = HTTP_GET; break;
    }
    const char *q = strchr(r->uri, '?');
    int plen = q ? q - r->uri : strlen(r->uri);
    _url = url_decode(r->uri, plen);
    if (q) parse_args(this, q + 1, strlen(q + 1), false);
    _host = r->host;
    _ctype = r->type;
    _clen = r->body_len;
    _client._ip = r->client_ip;
    if (r->host[0]) _reqHeaders.push_back(new AsyncWebHeader("Host", r->host));
    if (r->if_none_match[0]) _reqHeaders.push_back(new AsyncWebHeader("If-None-Match", r->if_none_match));
    if (r->type[0]) _reqHeaders.push_back(new AsyncWebHeader("Content-Type", r->type));
}

AsyncWebServerRequest::~AsyncWebServerRequest()
{
    if (_onDisconnect) _onDisconnect();
    for (auto *p : _params) delete p;
    for (auto *h : _reqHeaders) delete h;
    delete _response;
    if (_tempObject) free(_tempObject);
    _tempFile.close();
}

const String &AsyncWebServerRequest::arg(const String &name) const
{
    static const String empty;
    for (auto *p : _params) if (p->name() == name) return p->value();
    return empty;
}
const String &AsyncWebServerRequest::arg(size_t i) const { static const String empty; return i < _params.size() ? _params[i]->value() : empty; }
const String &AsyncWebServerRequest::argName(size_t i) const { static const String empty; return i < _params.size() ? _params[i]->name() : empty; }
bool AsyncWebServerRequest::hasArg(const char *name) const
{
    for (auto *p : _params) if (p->name() == name) return true;
    return false;
}
bool AsyncWebServerRequest::hasParam(const String &name, bool post, bool file) const { return getParam(name, post, file) != nullptr; }
AsyncWebParameter *AsyncWebServerRequest::getParam(const String &name, bool post, bool file) const
{
    for (auto *p : _params) if (p->name() == name && p->isPost() == post && p->isFile() == file) return p;
    return nullptr;
}
AsyncWebHeader *AsyncWebServerRequest::getHeader(const String &name) const
{
    for (auto *h : _reqHeaders) if (h->name().equalsIgnoreCase(name)) return h;
    return nullptr;
}

void AsyncWebServerRequest::send(AsyncWebServerResponse *response)
{
    if (!response) return;
    if (_response) { delete response; return; }    // the first answer stands
    _response = response;
}

void AsyncWebServerRequest::redirect(const String &url)
{
    AsyncWebServerResponse *r = beginResponse(302);
    r->addHeader("Location", url);
    send(r);
}

// ---------------------------------------------------------------- responses

void AsyncProgmemResponse::_body(const uint8_t *&data, size_t &len)
{
    if (!_cb) { data = _content; len = _len; return; }
    // fill in %NAME% placeholders, as ESPAsyncWebServer's template processing does
    _filled = String();
    _filled.reserve(_len + 256);
    const char *s = (const char *)_content, *end = s + _len;
    while (s < end) {
        const char *pct = (const char *)memchr(s, '%', end - s);
        if (!pct) { _filled.concat(s, end - s); break; }
        _filled.concat(s, pct - s);
        const char *q = pct + 1;
        while (q < end && q - pct <= 32 && (isalnum((unsigned char)*q) || *q == '_')) q++;
        if (q < end && *q == '%' && q > pct + 1) {
            _filled += _cb(String(pct + 1, q - pct - 1));
            s = q + 1;
        } else if (q < end && *q == '%' && q == pct + 1) {
            _filled += '%';
            s = q + 1;
        } else {
            _filled += '%';
            s = pct + 1;
        }
    }
    data = (const uint8_t *)_filled.c_str();
    len = _filled.length();
}

void AsyncAbstractResponse::_body(const uint8_t *&data, size_t &len)
{
    _collected.clear();
    if (_contentLength) {
        _collected.resize(_contentLength);
        _sentLength = 0;
        size_t n = _fillBuffer(_collected.data(), _contentLength);
        _sentLength += n;
        _collected.resize(n);
    }
    data = _collected.data();
    len = _collected.size();
}

void AsyncChunkedResponse::_body(const uint8_t *&data, size_t &len)
{
    _collected.clear();
    uint8_t chunk[1460];
    for (int guard = 0; guard < 4096; guard++) {
        size_t n = _filler(chunk, sizeof(chunk), _collected.size());
        if (!n) break;
        _collected.insert(_collected.end(), chunk, chunk + n);
    }
    data = _collected.data();
    len = _collected.size();
}

static const char *type_for(const String &path)
{
    static const struct { const char *ext, *type; } types[] = {
        {".htm", "text/html"}, {".html", "text/html"}, {".css", "text/css"}, {".js", "application/javascript"},
        {".json", "application/json"}, {".png", "image/png"}, {".gif", "image/gif"}, {".jpg", "image/jpeg"},
        {".ico", "image/x-icon"}, {".svg", "image/svg+xml"}, {".txt", "text/plain"},
    };
    for (auto &t : types) if (path.endsWith(t.ext)) return t.type;
    return "application/octet-stream";
}

AsyncFileResponse::AsyncFileResponse(FS &fs, const String &path, const String &type, bool download)
{
    _code = 200;
    String p = path;
    File f = fs.open(p, "r");
    if ((!f || f.isDirectory()) && fs.exists(p + ".gz")) {
        f = fs.open(p + ".gz", "r");
        addHeader("Content-Encoding", "gzip");
    }
    _contentType = type.length() ? type : String(type_for(path));
    if (!f || f.isDirectory()) { _code = 404; _contentType = "text/plain"; return; }
    _buf.resize(f.size());
    _buf.resize(f.read(_buf.data(), _buf.size()));
    _contentLength = _buf.size();
    _ok = true;
    if (download) {
        const char *name = strrchr(path.c_str(), '/');
        addHeader("Content-Disposition", String("attachment; filename=\"") + (name ? name + 1 : path.c_str()) + "\"");
    }
}

// ---------------------------------------------------------------- handlers and the server

// the server with the handlers (set as they are added: the window's own requests are answered before
// the network is up)
static AsyncWebServer *s_server;

bool AsyncCallbackWebHandler::canHandle(AsyncWebServerRequest *request)
{
    if (!_onRequest) return false;
    if (!(_method & request->method())) return false;
    const String &url = request->url();
    if (_uri.length() && _uri.startsWith("/*.")) {
        if (!url.endsWith(_uri.substring(_uri.lastIndexOf('.')))) return false;
    } else if (_uri.length() && _uri.endsWith("*")) {
        if (!url.startsWith(_uri.substring(0, _uri.length() - 1))) return false;
    } else if (_uri.length() && _uri != url && !url.startsWith(_uri + "/")) {
        return false;
    }
    return true;
}

AsyncCallbackWebHandler &AsyncWebServer::on(const char *uri, WebRequestMethodComposite method, ArRequestHandlerFunction fn,
                                            ArUploadHandlerFunction up, ArBodyHandlerFunction body)
{
    s_server = this;
    AsyncCallbackWebHandler *h = new AsyncCallbackWebHandler(uri, method, fn, up, body);
    _handlers.push_back(h);
    return *h;
}

bool AsyncWebServer::removeHandler(AsyncWebHandler *h)
{
    for (size_t i = 0; i < _handlers.size(); i++) if (_handlers[i] == h) { _handlers.erase(_handlers.begin() + i); return true; }
    return false;
}

static bool s_started;

void AsyncWebServer::begin()
{
    s_server = this;
    if (s_started || !bv) return;
    s_started = bv->http_open(WLED_HTTP_PORT) == 0;
    bv->log(s_started ? "WLED: web pages on port 8080" : "WLED: the web server could not start");
}

void AsyncWebServer::_handle(AsyncWebServerRequest *r, const uint8_t *body, size_t len)
{
    AsyncWebHandler *h = nullptr;
    for (auto *c : _handlers) if (c->canHandle(r)) { h = c; break; }
    bool form = r->_ctype.startsWith("application/x-www-form-urlencoded");
    bool multipart = r->_ctype.startsWith("multipart/form-data");
    if (body && len && form) parse_args(r, (const char *)body, len, true);
    if (!h) {
        if (_notFound) _notFound(r);
        else r->send(404);
        return;
    }
    if (body && len) {
        if (multipart) parse_multipart(r, h, body, len);
        else if (!form) h->handleBody(r, (uint8_t *)body, len, 0, len);
    }
    h->handleRequest(r);
}

int bevel_http_port() { return s_started ? WLED_HTTP_PORT : 0; }

// A request from the program's own window (its web view, ui.cpp), answered by the same handlers
// without the network. It comes from this device's own address, so WLED treats it as local (the
// settings pages ask for that).
bool bevel_http_local(const char *path, const char *method, const char *ctype, const char *body, int len, web_answer_t *a)
{
    if (!s_server) return false;
    static bv_http_req_t req;
    memset(&req, 0, sizeof(req));
    static const struct { const char *name; int bit; } methods[] = {{"POST", BV_HTTP_POST}, {"DELETE", BV_HTTP_DELETE},
        {"PUT", BV_HTTP_PUT}, {"PATCH", BV_HTTP_PATCH}, {"HEAD", BV_HTTP_HEAD}, {"OPTIONS", BV_HTTP_OPTIONS}};
    req.method = BV_HTTP_GET;
    for (auto &m : methods) if (method && !strcasecmp(method, m.name)) req.method = m.bit;
    strlcpy(req.uri, path && *path ? path : "/", sizeof(req.uri));
    strlcpy(req.type, ctype ? ctype : "", sizeof(req.type));
    strlcpy(req.host, "localhost", sizeof(req.host));
    req.body = (const uint8_t *)body;
    req.body_len = body ? len : 0;
    req.client_ip = (uint32_t)Network.localIP();
    AsyncWebServerRequest *r = new AsyncWebServerRequest(&req);
    s_server->_handle(r, req.body, req.body_len);
    AsyncWebServerResponse *resp = r->_response;
    memset(a, 0, sizeof(*a));
    if (!resp) {
        a->status = 500;
    } else {
        const uint8_t *data;
        size_t n;
        resp->_body(data, n);
        a->status = resp->_code;
        strlcpy(a->type, resp->_contentType.length() ? resp->_contentType.c_str() : "text/plain", sizeof(a->type));
        // "name: value\n" each, as the engine takes them
        String hdr;
        for (auto &h : DefaultHeaders::Instance()._h) hdr += h.toString();
        for (auto &h : resp->_headers) hdr += h.toString();
        hdr.replace("\r", "");
        a->headers = (char *)malloc(hdr.length() + 1);
        if (a->headers) memcpy(a->headers, hdr.c_str(), hdr.length() + 1);
        a->body = (char *)malloc(n + 1);
        if (a->body) { memcpy(a->body, data, n); a->body[n] = 0; a->len = (int)n; }
    }
    delete r;
    return true;
}

// Answer what the OS has queued: called from the main loop
void bevel_http_poll()
{
    static bv_http_req_t req;
    if (!s_started || !s_server) return;
    for (int i = 0; i < 4; i++) {
        if (!bv->http_next(&req, 0)) return;
        AsyncWebServerRequest *r = new AsyncWebServerRequest(&req);
        s_server->_handle(r, req.body, req.body_len);
        AsyncWebServerResponse *resp = r->_response;
        if (!resp) {
            bv->http_reply(500, "text/plain", nullptr, "No response", 11);
        } else {
            const uint8_t *data;
            size_t n;
            resp->_body(data, n);
            String hdr;
            for (auto &h : DefaultHeaders::Instance()._h) hdr += h.toString();
            for (auto &h : resp->_headers) hdr += h.toString();
            String type = resp->_contentType.length() ? resp->_contentType : String("text/plain");
            bv->http_reply(resp->_code, type.c_str(), hdr.c_str(), data, (int)n);
        }
        delete r;
    }
}

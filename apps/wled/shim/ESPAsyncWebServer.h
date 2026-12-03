// A small, synchronous stand-in for ESPAsyncWebServer. The OS's web server (bevel.h http_*) queues
// each request for the program; the glue (bevel_server.cpp) takes it in the main loop, runs WLED's
// handler for it here, and sends the response the handler made. Nothing runs on another thread.
#pragma once
#include <vector>
#include "Arduino.h"
#include "FS.h"
#include "AsyncTCP.h"

static const char CONTENT_TYPE_CSS[] = "text/css";
static const char CONTENT_TYPE_HTML[] = "text/html";
static const char CONTENT_TYPE_JAVASCRIPT[] = "application/javascript";
static const char CONTENT_TYPE_JSON[] = "application/json";
static const char CONTENT_TYPE_PLAIN[] = "text/plain";

typedef enum : uint8_t {
    HTTP_GET = 0b00000001, HTTP_POST = 0b00000010, HTTP_DELETE = 0b00000100, HTTP_PUT = 0b00001000,
    HTTP_PATCH = 0b00010000, HTTP_HEAD = 0b00100000, HTTP_OPTIONS = 0b01000000, HTTP_ANY = 0b01111111,
} WebRequestMethod;
typedef uint8_t WebRequestMethodComposite;

class AsyncWebServerRequest;
class AsyncWebServerResponse;
typedef std::function<void(AsyncWebServerRequest *request)> ArRequestHandlerFunction;
typedef std::function<void(AsyncWebServerRequest *request, const String &filename, size_t index, uint8_t *data, size_t len, bool final)> ArUploadHandlerFunction;
typedef std::function<void(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)> ArBodyHandlerFunction;
typedef std::function<String(const String &)> AwsTemplateProcessor;
typedef std::function<size_t(uint8_t *buffer, size_t maxLen, size_t index)> AwsResponseFiller;
typedef std::function<void(void)> ArDisconnectHandler;


class AsyncWebParameter {
public:
    AsyncWebParameter(const String &n, const String &v, bool post = false, bool file = false, size_t size = 0)
        : _name(n), _value(v), _post(post), _file(file), _size(size) {}
    const String &name() const { return _name; }
    const String &value() const { return _value; }
    bool isPost() const { return _post; }
    bool isFile() const { return _file; }
    size_t size() const { return _size; }
private:
    String _name, _value;
    bool _post, _file;
    size_t _size;
};

class AsyncWebHeader {
public:
    AsyncWebHeader(const String &n, const String &v) : _name(n), _value(v) {}
    const String &name() const { return _name; }
    const String &value() const { return _value; }
    String toString() const { return _name + ": " + _value + "\r\n"; }
private:
    String _name, _value;
};

// ---------------------------------------------------------------- responses

class AsyncWebServerResponse {
public:
    AsyncWebServerResponse() {}
    virtual ~AsyncWebServerResponse() {}
    void setCode(int code) { _code = code; }
    void setContentLength(size_t len) { _contentLength = len; }
    void setContentType(const String &type) { _contentType = type; }
    void addHeader(const String &name, const String &value) { _headers.push_back(AsyncWebHeader(name, value)); }
    virtual bool _sourceValid() const { return false; }
    // The whole body, in memory: data points at it for len bytes (owned by the response).
    virtual void _body(const uint8_t *&data, size_t &len) { data = nullptr; len = 0; }
    int _code = 200;
    String _contentType;
    size_t _contentLength = 0;
    size_t _sentLength = 0;
    std::vector<AsyncWebHeader> _headers;
};

class AsyncBasicResponse : public AsyncWebServerResponse {
public:
    AsyncBasicResponse(int code, const String &type = String(), const String &content = String()) : _content(content)
    {
        _code = code; _contentType = type; _contentLength = content.length();
    }
    bool _sourceValid() const override { return true; }
    void _body(const uint8_t *&data, size_t &len) override { data = (const uint8_t *)_content.c_str(); len = _content.length(); }
private:
    String _content;
};

// A block of memory, sent as it is, or with %NAME% placeholders filled in by a template processor
class AsyncProgmemResponse : public AsyncWebServerResponse {
public:
    AsyncProgmemResponse(int code, const String &type, const uint8_t *content, size_t len, AwsTemplateProcessor cb = nullptr)
        : _content(content), _len(len), _cb(cb)
    {
        _code = code; _contentType = type; _contentLength = len;
    }
    bool _sourceValid() const override { return true; }
    void _body(const uint8_t *&data, size_t &len) override;
private:
    const uint8_t *_content;
    size_t _len;
    AwsTemplateProcessor _cb;
    String _filled;
};

class AsyncResponseStream : public AsyncWebServerResponse, public Print {
public:
    AsyncResponseStream(const String &type, size_t bufferSize = 1460) { _contentType = type; _buf.reserve(bufferSize); }
    bool _sourceValid() const override { return true; }
    size_t write(uint8_t c) override { _buf.push_back(c); return 1; }
    size_t write(const uint8_t *data, size_t len) override { _buf.insert(_buf.end(), data, data + len); return len; }
    using Print::write;
    void _body(const uint8_t *&data, size_t &len) override { data = _buf.data(); len = _buf.size(); }
private:
    std::vector<uint8_t> _buf;
};

// A response that makes its body in pieces (_fillBuffer); collected whole here
class AsyncAbstractResponse : public AsyncWebServerResponse {
public:
    virtual size_t _fillBuffer(uint8_t *buf, size_t maxLen) { return 0; }
    void _body(const uint8_t *&data, size_t &len) override;
protected:
    std::vector<uint8_t> _collected;
};

class AsyncChunkedResponse : public AsyncAbstractResponse {
public:
    AsyncChunkedResponse(const String &type, AwsResponseFiller filler) : _filler(filler) { _contentType = type; _code = 200; }
    bool _sourceValid() const override { return true; }
    void _body(const uint8_t *&data, size_t &len) override;
private:
    AwsResponseFiller _filler;
};

class AsyncFileResponse : public AsyncWebServerResponse {
public:
    AsyncFileResponse(FS &fs, const String &path, const String &type, bool download);
    bool _sourceValid() const override { return _ok; }
    void _body(const uint8_t *&data, size_t &len) override { data = _buf.data(); len = _buf.size(); }
private:
    std::vector<uint8_t> _buf;
    bool _ok = false;
};

// A buffer WLED fills and hands to send() (from the Aircoookie fork's API)
class DynamicBuffer {
public:
    explicit DynamicBuffer(size_t n) : _d((char *)malloc(n ? n : 1)), _n(_d ? n : 0) {}
    DynamicBuffer(DynamicBuffer &&o) : _d(o._d), _n(o._n) { o._d = nullptr; o._n = 0; }
    ~DynamicBuffer() { free(_d); }
    char *data() { return _d; }
    size_t size() const { return _n; }
private:
    char *_d; size_t _n;
};
static inline String toString(DynamicBuffer &&b) { return String(b.data() ? b.data() : ""); }

// ---------------------------------------------------------------- the request

class AsyncWebServerRequest {
public:
    AsyncWebServerRequest(const bv_http_req_t *r);
    ~AsyncWebServerRequest();

    const String &url() const { return _url; }
    WebRequestMethodComposite method() const { return _method; }
    const String &host() const { return _host; }
    const String &contentType() const { return _ctype; }
    size_t contentLength() const { return _clen; }
    AsyncClient *client() { return &_client; }

    size_t args() const { return _params.size(); }
    size_t params() const { return _params.size(); }
    const String &arg(const String &name) const;
    const String &arg(const char *name) const { return arg(String(name)); }
    const String &arg(const __FlashStringHelper *name) const { return arg(String(name)); }
    const String &arg(size_t i) const;
    const String &argName(size_t i) const;
    bool hasArg(const char *name) const;
    bool hasArg(const String &name) const { return hasArg(name.c_str()); }
    bool hasArg(const __FlashStringHelper *name) const { return hasArg(reinterpret_cast<const char *>(name)); }
    bool hasParam(const String &name, bool post = false, bool file = false) const;
    bool hasParam(const __FlashStringHelper *name, bool post = false, bool file = false) const { return hasParam(String(name), post, file); }
    AsyncWebParameter *getParam(const String &name, bool post = false, bool file = false) const;
    AsyncWebParameter *getParam(const __FlashStringHelper *name, bool post = false, bool file = false) const { return getParam(String(name), post, file); }
    AsyncWebParameter *getParam(size_t i) const { return i < _params.size() ? _params[i] : nullptr; }
    bool hasHeader(const String &name) const { return getHeader(name) != nullptr; }
    bool hasHeader(const __FlashStringHelper *name) const { return hasHeader(String(name)); }
    AsyncWebHeader *getHeader(const String &name) const;
    AsyncWebHeader *getHeader(const __FlashStringHelper *name) const { return getHeader(String(name)); }
    void addInterestingHeader(const String &) {}

    void send(AsyncWebServerResponse *response);
    void send(int code, const String &type = String(), const String &content = String()) { send(beginResponse(code, type, content)); }
    void send(int code, const String &type, const char *content) { send(code, type, String(content)); }
    void send(int code, const __FlashStringHelper *type, const __FlashStringHelper *content) { send(code, String(type), String(content)); }
    void send(FS &fs, const String &path, const String &type = String(), bool download = false) { send(beginResponse(fs, path, type, download)); }
    void send_P(int code, const String &type, const uint8_t *content, size_t len, AwsTemplateProcessor cb = nullptr) { send(beginResponse_P(code, type, content, len, cb)); }
    void send_P(int code, const String &type, const char *content, AwsTemplateProcessor cb = nullptr) { send_P(code, type, (const uint8_t *)content, strlen(content), cb); }
    void sendChunked(const String &type, AwsResponseFiller filler) { send(new AsyncChunkedResponse(type, filler)); }
    void redirect(const String &url);
    AsyncWebServerResponse *beginResponse(int code, const String &type = String(), const String &content = String()) { return new AsyncBasicResponse(code, type, content); }
    AsyncWebServerResponse *beginResponse(FS &fs, const String &path, const String &type = String(), bool download = false, AwsTemplateProcessor = nullptr) { return new AsyncFileResponse(fs, path, type, download); }
    AsyncWebServerResponse *beginResponse_P(int code, const String &type, const uint8_t *content, size_t len, AwsTemplateProcessor cb = nullptr) { return new AsyncProgmemResponse(code, type, content, len, cb); }
    AsyncWebServerResponse *beginResponse_P(int code, const String &type, const char *content, AwsTemplateProcessor cb = nullptr) { return beginResponse_P(code, type, (const uint8_t *)content, strlen(content), cb); }
    AsyncResponseStream *beginResponseStream(const String &type, size_t bufferSize = 1460) { return new AsyncResponseStream(type, bufferSize); }
    void deferResponse() { send(503); }
    void onDisconnect(ArDisconnectHandler fn) { _onDisconnect = fn; }

    void *_tempObject = nullptr;
    File _tempFile;

    // for the glue
    AsyncWebServerResponse *_response = nullptr;
    std::vector<AsyncWebParameter *> _params;
    std::vector<AsyncWebHeader *> _reqHeaders;
    String _url, _host, _ctype;
    WebRequestMethodComposite _method = HTTP_GET;
    size_t _clen = 0;
    AsyncClient _client;
    ArDisconnectHandler _onDisconnect;
};

// ---------------------------------------------------------------- handlers and the server

class AsyncWebHandler {
public:
    virtual ~AsyncWebHandler() {}
    virtual bool canHandle(AsyncWebServerRequest *request) { return false; }
    virtual void handleRequest(AsyncWebServerRequest *request) {}
    virtual void handleUpload(AsyncWebServerRequest *request, const String &filename, size_t index, uint8_t *data, size_t len, bool final) {}
    virtual void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {}
    virtual bool isRequestHandlerTrivial() { return true; }
};

class AsyncCallbackWebHandler : public AsyncWebHandler {
public:
    AsyncCallbackWebHandler(const String &uri, WebRequestMethodComposite method, ArRequestHandlerFunction req,
                            ArUploadHandlerFunction up = nullptr, ArBodyHandlerFunction body = nullptr)
        : _uri(uri), _method(method), _onRequest(req), _onUpload(up), _onBody(body) {}
    bool canHandle(AsyncWebServerRequest *request) override;
    void handleRequest(AsyncWebServerRequest *request) override { if (_onRequest) _onRequest(request); else request->send(500); }
    void handleUpload(AsyncWebServerRequest *request, const String &filename, size_t index, uint8_t *data, size_t len, bool final) override
    {
        if (_onUpload) _onUpload(request, filename, index, data, len, final);
    }
    void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override
    {
        if (_onBody) _onBody(request, data, len, index, total);
    }
    bool isRequestHandlerTrivial() override { return !_onRequest; }
private:
    String _uri;
    WebRequestMethodComposite _method;
    ArRequestHandlerFunction _onRequest;
    ArUploadHandlerFunction _onUpload;
    ArBodyHandlerFunction _onBody;
};

struct AsyncWebServerQueueLimits { size_t a, b, c, d; };

class AsyncWebServer {
public:
    AsyncWebServer(uint16_t port) : _port(port) {}
    AsyncWebServer(uint16_t port, const AsyncWebServerQueueLimits &) : _port(port) {}
    void begin();
    void end() {}
    void reset() {}
    AsyncCallbackWebHandler &on(const char *uri, ArRequestHandlerFunction fn) { return on(uri, HTTP_ANY, fn); }
    AsyncCallbackWebHandler &on(const char *uri, WebRequestMethodComposite method, ArRequestHandlerFunction fn,
                                ArUploadHandlerFunction up = nullptr, ArBodyHandlerFunction body = nullptr);
    AsyncCallbackWebHandler &on(const String &uri, WebRequestMethodComposite method, ArRequestHandlerFunction fn,
                                ArUploadHandlerFunction up = nullptr, ArBodyHandlerFunction body = nullptr) { return on(uri.c_str(), method, fn, up, body); }
    AsyncCallbackWebHandler &on(const __FlashStringHelper *uri, WebRequestMethodComposite method, ArRequestHandlerFunction fn,
                                ArUploadHandlerFunction up = nullptr, ArBodyHandlerFunction body = nullptr)
    {
        return on(reinterpret_cast<const char *>(uri), method, fn, up, body);
    }
    AsyncWebHandler &addHandler(AsyncWebHandler *h) { _handlers.push_back(h); return *h; }
    bool removeHandler(AsyncWebHandler *h);
    void onNotFound(ArRequestHandlerFunction fn) { _notFound = fn; }
    void printStatus(Print &) {}
    // the glue: handle one request from the OS
    void _handle(AsyncWebServerRequest *request, const uint8_t *body, size_t len);
    uint16_t _port;
private:
    std::vector<AsyncWebHandler *> _handlers;
    ArRequestHandlerFunction _notFound;
};

// Headers added to every response (CORS)
class DefaultHeaders {
public:
    static DefaultHeaders &Instance() { static DefaultHeaders d; return d; }
    void addHeader(const String &name, const String &value) { _h.push_back(AsyncWebHeader(name, value)); }
    std::vector<AsyncWebHeader> _h;
};

// WebSockets are off in this build (WLED_DISABLE_WEBSOCKETS): the page polls /json instead
class AsyncWebSocketClient;
class AsyncWebSocket;
typedef enum { WS_EVT_CONNECT, WS_EVT_DISCONNECT, WS_EVT_PONG, WS_EVT_ERROR, WS_EVT_DATA } AwsEventType;

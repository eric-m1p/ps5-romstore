// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "host_api.hpp"
#include "link_install.hpp"
#include <cctype>
#include <cmath>
#include <cstring>

namespace {
struct Value { JSContext* ctx; JSValue value; ~Value() { JS_FreeValue(ctx, value); } };

bool text(JSContext* ctx, JSValueConst value, std::string& out, std::size_t limit) {
  if (!JS_IsString(value)) return false;
  std::size_t size = 0;
  const char* bytes = JS_ToCStringLen(ctx, &size, value);
  if (!bytes) return false;
  const bool ok = size <= limit && !std::memchr(bytes, 0, size) && !std::memchr(bytes, '\n', size) && !std::memchr(bytes, '\r', size);
  if (ok) out.assign(bytes, size);
  JS_FreeCString(ctx, bytes);
  return ok;
}
bool text_option(JSContext* ctx, JSValueConst options, const char* name, std::string& out, std::size_t limit) {
  Value value{ctx, JS_GetPropertyStr(ctx, options, name)};
  return JS_IsUndefined(value.value) || JS_IsNull(value.value) || text(ctx, value.value, out, limit);
}
bool number_option(JSContext* ctx, JSValueConst options, const char* name, double least, double most, double& out) {
  Value value{ctx, JS_GetPropertyStr(ctx, options, name)};
  if (JS_IsUndefined(value.value)) return true;
  double number = 0;
  if (!JS_IsNumber(value.value) || JS_ToFloat64(ctx, &number, value.value) || number != std::floor(number) || number < least || number > most) return false;
  out = number;
  return true;
}
bool flag(JSContext* ctx, JSValueConst options, const char* name) {
  Value value{ctx, JS_GetPropertyStr(ctx, options, name)};
  return JS_ToBool(ctx, value.value) == 1;
}
bool web_address(const std::string& url) { return url.starts_with("https://") || url.starts_with("http://"); }

JSValue probe(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  std::string url, error;
  std::vector<std::string> headers;
  if (argc < 2 || !text(ctx, argv[0], url, 8192) || !web_address(url) || !JS_IsObject(argv[1]) || !ps5_react_request_headers(ctx, argv[1], headers))
    return JS_ThrowTypeError(ctx, "links.probe: expected an http(s) URL and options");
  const auto id = link_install::probe(std::move(url), std::move(headers), error);
  return id ? JS_NewUint32(ctx, id) : JS_ThrowPlainError(ctx, "links.probe: %s", error.c_str());
}

JSValue install(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  link_install::Request request;
  auto& source = request.source;
  double total = 0, window = double(source.window_bytes), block = double(source.block_bytes), connections = source.connections,
         hold = source.hold_ms, port = source.port;
  if (argc < 1 || !JS_IsObject(argv[0]) || !text_option(ctx, argv[0], "url", source.url, 8192) || !web_address(source.url) ||
      !ps5_react_request_headers(ctx, argv[0], source.headers) || !text_option(ctx, argv[0], "token", source.token, 64) ||
      !text_option(ctx, argv[0], "etag", source.etag, 512) || !text_option(ctx, argv[0], "lastModified", source.last_modified, 128) ||
      !text_option(ctx, argv[0], "headDigest", source.head_digest, 64) || !text_option(ctx, argv[0], "contentId", request.content_id, 36) ||
      !text_option(ctx, argv[0], "name", request.name, 200) || !number_option(ctx, argv[0], "size", 4096, 9007199254740991.0, total) ||
      !number_option(ctx, argv[0], "windowBytes", 512 * 1024, 512.0 * 1024 * 1024, window) ||
      !number_option(ctx, argv[0], "blockBytes", 256 * 1024, 16.0 * 1024 * 1024, block) ||
      !number_option(ctx, argv[0], "connections", 1, 16, connections) || !number_option(ctx, argv[0], "holdMs", 0, 3600'000, hold) ||
      !number_option(ctx, argv[0], "port", 0, 65535, port))
    return JS_ThrowTypeError(ctx, "links.install: invalid options");
  bool token_ok = source.token.size() == 32;
  for (const char c : source.token) token_ok = token_ok && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
  if (!token_ok || !total || request.content_id.size() != 36) return JS_ThrowTypeError(ctx, "links.install: expected a token, a size and a content ID");
  source.total = static_cast<std::uint64_t>(total);
  source.window_bytes = static_cast<std::uint64_t>(window);
  source.block_bytes = static_cast<std::uint64_t>(block);
  source.connections = static_cast<unsigned>(connections);
  source.hold_ms = static_cast<unsigned>(hold);
  source.port = static_cast<std::uint16_t>(port);
  request.update = flag(ctx, argv[0], "update");
  request.resume = flag(ctx, argv[0], "resume");
  std::string error;
  const auto id = link_install::install(std::move(request), error);
  return id ? JS_NewUint32(ctx, id) : JS_ThrowPlainError(ctx, "links.install: %s", error.c_str());
}

JSValue set_source(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  std::uint32_t id = 0;
  std::string url;
  std::vector<std::string> headers;
  if (argc < 3 || JS_ToUint32(ctx, &id, argv[0]) || !text(ctx, argv[1], url, 8192) || !web_address(url) || !JS_IsObject(argv[2]) ||
      !ps5_react_request_headers(ctx, argv[2], headers)) return JS_ThrowTypeError(ctx, "links.setSource: expected a task ID, an http(s) URL and options");
  link_install::set_source(id, url, headers);
  return JS_UNDEFINED;
}

JSValue cancel(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  std::uint32_t id = 0;
  if (!argc || JS_ToUint32(ctx, &id, argv[0])) return JS_ThrowTypeError(ctx, "links.cancel: expected task id");
  link_install::cancel(id);
  return JS_UNDEFINED;
}

JSValue token(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  const std::string value = link_install::token();
  return value.empty() ? JS_ThrowPlainError(ctx, "links.token: no randomness") : JS_NewString(ctx, value.c_str());
}

JSValue poll(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  JSValue out = JS_NewArray(ctx);
  std::uint32_t index = 0;
  for (const auto& snapshot : link_install::poll()) {
    JSValue item = JS_NewObject(ctx);
    const auto string = [&](const char* name, const std::string& value) { JS_SetPropertyStr(ctx, item, name, JS_NewStringLen(ctx, value.data(), value.size())); };
    const auto number = [&](const char* name, double value) { JS_SetPropertyStr(ctx, item, name, JS_NewFloat64(ctx, value)); };
    JS_SetPropertyStr(ctx, item, "id", JS_NewUint32(ctx, snapshot.id));
    string("state", snapshot.state); string("error", snapshot.error); string("code", snapshot.code);
    if (snapshot.probed) {
      const auto& probe = snapshot.probe;
      JSValue found = JS_NewObject(ctx);
      const auto field = [&](const char* name, const std::string& value) { JS_SetPropertyStr(ctx, found, name, JS_NewStringLen(ctx, value.data(), value.size())); };
      JS_SetPropertyStr(ctx, found, "size", JS_NewFloat64(ctx, double(probe.total)));
      field("etag", probe.etag); field("lastModified", probe.last_modified); field("contentId", probe.content_id);
      field("headDigest", probe.head_digest); field("platform", probe.ps5 ? "ps5" : "ps4");
      JS_SetPropertyStr(ctx, found, "update", JS_NewBool(ctx, probe.update));
      JS_SetPropertyStr(ctx, item, "probe", found);
    }
    number("httpStatus", double(snapshot.http_status));
    number("result", snapshot.result);
    string("status", snapshot.status);
    number("written", double(snapshot.written));
    JS_SetPropertyStr(ctx, item, "total", snapshot.total ? JS_NewFloat64(ctx, double(snapshot.total)) : JS_NULL);
    JS_SetPropertyStr(ctx, item, "submitted", JS_NewBool(ctx, snapshot.submitted));
    JS_SetPropertyStr(ctx, item, "handed", JS_NewBool(ctx, snapshot.handed));
    JS_SetPropertyStr(ctx, item, "consoleCancelled", JS_NewBool(ctx, snapshot.console_cancelled));
    const auto& relay = snapshot.relay;
    number("delivered", double(relay.delivered)); number("received", double(relay.fetched)); number("buffered", double(relay.buffered));
    number("window", double(relay.window)); number("connections", relay.connections); number("waitingMs", double(relay.waiting_ms));
    number("idleMs", double(relay.idle_ms)); string("sourceError", relay.source_error);
    JS_SetPropertyStr(ctx, item, "sourceGone", JS_NewBool(ctx, relay.source_gone));
    JS_SetPropertyUint32(ctx, out, index++, item);
  }
  return out;
}
}

JSValue ps5_react_link_api(JSContext* ctx) {
  JSValue api = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, api, "probe", JS_NewCFunction(ctx, probe, "probe", 2));
  JS_SetPropertyStr(ctx, api, "install", JS_NewCFunction(ctx, install, "install", 1));
  JS_SetPropertyStr(ctx, api, "setSource", JS_NewCFunction(ctx, set_source, "setSource", 3));
  JS_SetPropertyStr(ctx, api, "cancel", JS_NewCFunction(ctx, cancel, "cancel", 1));
  JS_SetPropertyStr(ctx, api, "token", JS_NewCFunction(ctx, token, "token", 0));
  JS_SetPropertyStr(ctx, api, "poll", JS_NewCFunction(ctx, poll, "poll", 0));
  return api;
}

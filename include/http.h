#pragma once
#include "types.h"
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace smt {
/// An HTTPS request: GET without a body, else POST. Windows uses WinHTTP, Linux the system's libcurl, loaded when
/// first used so the game runs without it.
struct HttpRequest {
    std::string url;
    std::vector<std::string> headers;  ///< "Name: value"
    std::span<const u8> body;
};

/// Sends `request`, follows redirects and puts the response body in `out`. A status of 400 or more is an error.
/// @return an error, empty on success
std::string sendHttp(const HttpRequest &request, std::vector<u8> &out, std::stop_token stop);
/// GET of `url`, the FetchFunction of the update check.
std::string fetchHttp(const std::string &url, std::vector<u8> &out, std::stop_token stop);
}

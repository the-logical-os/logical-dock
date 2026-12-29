#pragma once

#include <cstdio>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ldock {

inline std::vector<std::string> parseUriList(std::string_view raw) {
  std::vector<std::string> uris;
  size_t start = 0;
  while (start < raw.size()) {
    size_t nl = raw.find('\n', start);
    std::string_view line = (nl == std::string_view::npos)
                                ? raw.substr(start)
                                : raw.substr(start, nl - start);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    if (!line.empty() && line.front() != '#')
      uris.emplace_back(line);
    if (nl == std::string_view::npos)
      break;
    start = nl + 1;
  }
  return uris;
}

inline std::string decodeFileUri(std::string_view uri) {
  std::string p(uri);
  if (p.rfind("file://", 0) == 0)
    p = p.substr(7);
  std::string decoded;
  decoded.reserve(p.size());
  for (size_t i = 0; i < p.size(); ++i) {
    if (p[i] == '%' && i + 2 < p.size()) {
      char hex[3] = {p[i + 1], p[i + 2], '\0'};
      int v = 0;
      if (std::sscanf(hex, "%x", &v) == 1) {
        decoded.push_back(static_cast<char>(v));
        i += 2;
        continue;
      }
    }
    decoded.push_back(p[i]);
  }
  while (decoded.size() > 1 && decoded.back() == '/')
    decoded.pop_back();
  return decoded;
}

inline std::string extractSingleLocalPath(const std::vector<std::string> &uris) {
  if (uris.size() != 1)
    return {};
  return decodeFileUri(uris[0]);
}

inline std::string encodeFileUri(std::string_view path) {
  std::string out = "file://";
  out.reserve(path.size() + 16);
  for (char ch : path) {
    unsigned char c = static_cast<unsigned char>(ch);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '_' ||
        c == '.' || c == '~') {
      out.push_back(ch);
    } else {
      char buf[4];
      std::snprintf(buf, sizeof(buf), "%%%02X", c);
      out += buf;
    }
  }
  return out;
}

} // namespace ldock

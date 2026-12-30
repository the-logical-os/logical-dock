#pragma once

#include <cctype>
#include <cstdio>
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

inline int uriHexVal(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

inline std::string decodeFileUri(std::string_view uri) {
  if (uri.empty())
    return {};
  std::string_view rawPath;
  if (uri.front() == '/') {
    rawPath = uri;
  } else if (uri.rfind("file:///", 0) == 0) {
    rawPath = uri.substr(7);
  } else if (uri.rfind("file://localhost/", 0) == 0) {
    rawPath = uri.substr(16);
  } else {
    return {};
  }

  std::string decoded;
  decoded.reserve(rawPath.size());
  for (size_t i = 0; i < rawPath.size(); ++i) {
    if (rawPath[i] == '\0')
      return {};
    if (rawPath[i] == '%' && i + 2 < rawPath.size() &&
        std::isxdigit(static_cast<unsigned char>(rawPath[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(rawPath[i + 2]))) {
      int hi = uriHexVal(rawPath[i + 1]);
      int lo = uriHexVal(rawPath[i + 2]);
      unsigned char byte = static_cast<unsigned char>((hi << 4) | lo);
      if (byte == 0)
        return {};
      decoded.push_back(static_cast<char>(byte));
      i += 2;
      continue;
    }
    decoded.push_back(rawPath[i]);
  }
  if (decoded.empty() || decoded.front() != '/')
    return {};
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

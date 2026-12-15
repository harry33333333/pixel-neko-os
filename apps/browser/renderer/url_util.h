/* Minimal URL resolution helpers shared by the renderer pieces. */
#ifndef NEKO_URL_UTIL_H
#define NEKO_URL_UTIL_H

#include <string>

namespace neko {

/* Resolve `rel` against `base` (RFC 3986-ish, enough for http/https/file/
 * data/about URLs and plain paths). Returns an absolute URL or `rel` itself
 * when it already has a scheme. */
std::string resolve_url(const std::string &base, const std::string &rel);
/* Part before '#' (the fragment is not part of a resource URL). */
std::string strip_fragment(const std::string &url);
std::string fragment_of(const std::string &url);
std::string scheme_of(const std::string &url);
/* scheme://host[:port] prefix ("" for opaque URLs). */
std::string origin_of(const std::string &url);
std::string lower_ascii(std::string s);
std::string trim_ascii(const std::string &s);

} // namespace neko

#endif

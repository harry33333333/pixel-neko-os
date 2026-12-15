#include "url_util.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace neko {

std::string lower_ascii(std::string s)
{
    for(char &c : s)
        if(c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

std::string trim_ascii(const std::string &s)
{
    size_t a = 0, b = s.size();
    while(a < b && std::isspace((unsigned char)s[a])) a++;
    while(b > a && std::isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

static bool has_scheme(const std::string &s)
{
    if(s.empty() || !std::isalpha((unsigned char)s[0])) return false;
    for(size_t i = 1; i < s.size(); i++)
    {
        unsigned char c = (unsigned char)s[i];
        if(c == ':') return true;
        if(!(std::isalnum(c) || c == '+' || c == '-' || c == '.')) return false;
    }
    return false;
}

std::string scheme_of(const std::string &url)
{
    if(!has_scheme(url)) return "";
    size_t colon = url.find(':');
    return lower_ascii(url.substr(0, colon));
}

std::string strip_fragment(const std::string &url)
{
    size_t hash = url.find('#');
    return hash == std::string::npos ? url : url.substr(0, hash);
}

std::string fragment_of(const std::string &url)
{
    size_t hash = url.find('#');
    return hash == std::string::npos ? "" : url.substr(hash + 1);
}

std::string origin_of(const std::string &url)
{
    size_t scheme_end = url.find(':');
    if(scheme_end == std::string::npos) return "";
    std::string scheme = lower_ascii(url.substr(0, scheme_end));
    if(scheme != "http" && scheme != "https" && scheme != "file" && scheme != "ws" && scheme != "wss") return scheme + ":";
    size_t pos = scheme_end + 1;
    if(pos + 1 < url.size() && url[pos] == '/' && url[pos + 1] == '/')
    {
        size_t host_start = pos + 2;
        size_t host_end = url.find_first_of("/?#", host_start);
        if(host_end == std::string::npos) host_end = url.size();
        return scheme + "://" + url.substr(host_start, host_end - host_start);
    }
    return scheme + ":";
}

static std::string normalize_path(const std::string &path)
{
    if(path.empty() || path[0] != '/') return path;
    bool trailing = path.size() > 1 && path.back() == '/';
    std::vector<std::string> segs;
    size_t i = 1;
    while(i <= path.size())
    {
        size_t j = path.find('/', i);
        if(j == std::string::npos) j = path.size();
        std::string seg = path.substr(i, j - i);
        if(seg == "..")
        {
            if(!segs.empty()) segs.pop_back();
        }
        else if(!seg.empty() && seg != ".")
        {
            segs.push_back(seg);
        }
        i = j + 1;
    }
    std::string out = "/";
    for(size_t k = 0; k < segs.size(); k++)
    {
        if(k) out += "/";
        out += segs[k];
    }
    if(trailing && out.size() > 1) out += "/";
    return out;
}

std::string resolve_url(const std::string &base_in, const std::string &rel_in)
{
    std::string rel = trim_ascii(rel_in);
    std::string base = trim_ascii(base_in);
    if(rel.empty()) return strip_fragment(base);
    if(has_scheme(rel))
    {
        // data:, javascript:, mailto: etc. are returned unchanged
        return rel;
    }
    if(rel.compare(0, 2, "//") == 0)
    {
        std::string scheme = scheme_of(base);
        return (scheme.empty() ? "http:" : scheme + ":") + rel;
    }
    if(rel[0] == '#')
    {
        return strip_fragment(base) + rel;
    }
    if(rel[0] == '?')
    {
        std::string b = strip_fragment(base);
        size_t q = b.find('?');
        if(q != std::string::npos) b = b.substr(0, q);
        return b + rel;
    }

    std::string b = strip_fragment(base);
    size_t scheme_end = b.find(':');
    std::string scheme, authority, path;
    if(scheme_end != std::string::npos)
    {
        scheme = b.substr(0, scheme_end);
        std::string rest = b.substr(scheme_end + 1);
        if(rest.compare(0, 2, "//") == 0)
        {
            size_t slash = rest.find('/', 2);
            if(slash == std::string::npos) { authority = rest.substr(2); path = "/"; }
            else { authority = rest.substr(2, slash - 2); path = rest.substr(slash); }
        }
        else
        {
            path = rest; // about:, data:, mailto: ...
        }
    }
    else
    {
        path = b;
    }
    size_t q = path.find('?');
    if(q != std::string::npos) path = path.substr(0, q);

    std::string new_path;
    if(rel[0] == '/')
    {
        new_path = rel;
    }
    else
    {
        std::string dir;
        size_t slash = path.rfind('/');
        if(slash != std::string::npos) dir = path.substr(0, slash + 1);
        else dir = "/";
        new_path = dir + rel;
    }
    // split query again
    std::string query;
    size_t rq = new_path.find('?');
    if(rq != std::string::npos) { query = new_path.substr(rq); new_path = new_path.substr(0, rq); }
    new_path = normalize_path(new_path);
    if(!scheme.empty())
    {
        if(!authority.empty() || b.compare(scheme_end + 1, 2, "//") == 0)
            return scheme + "://" + authority + new_path + query;
        return scheme + ":" + new_path + query;
    }
    return new_path + query;
}

} // namespace neko

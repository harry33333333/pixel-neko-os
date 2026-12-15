// Pixel Neko OS POSIX runtime smoke test (PXE_RUNTIME=posix).
//
// Exercises the C++17/20 STL surface that litehtml/curl/browser code uses
// (vector/string/map/unordered_map/function/shared_ptr/optional/variant/
// algorithm), plus pthreads, anonymous mmap, RTTI and basic BSD sockets.
// It is intentionally standalone and does not need a network connection.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

struct PolyBase {
    virtual ~PolyBase() = default;
    virtual int value() const { return 1; }
};
struct PolyDerived : PolyBase {
    int value() const override { return 42; }
};

static int rtti_probe(PolyBase* p) {
    PolyDerived* d = dynamic_cast<PolyDerived*>(p);
    return d ? d->value() : -1;
}

// Forces the compiler-rt/libgcc integer builtins in libpxec.a (128-bit
// division and popcount are emitted as __udivti3/__umodti3/__popcountdi2 by
// clang for x86_64-unknown-elf).  Mbed TLS bignum needs the same helpers.
static unsigned builtins_probe() {
    volatile unsigned __int128 a =
        ((unsigned __int128)0x123456789abcdef0ULL << 64) | 0xfedcba9876543210ULL;
    volatile unsigned __int128 b = 0x123456789ULL;
    unsigned __int128 q = a / b;
    unsigned __int128 r = a % b;
    unsigned long long qlo = (unsigned long long)q;
    unsigned long long rlo = (unsigned long long)r;
    int bits = __builtin_popcountll(qlo) + __builtin_clzll(rlo | 1ULL) +
               __builtin_ctzll(qlo | 1ULL);
    return (unsigned)((unsigned)qlo ^ (unsigned)rlo ^ (unsigned)bits);
}

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_key_t g_key;
static int g_once_count = 0;
static int g_counter = 0;
static int g_ready = 0;

static void once_init(void) {
    g_once_count++;
    (void)pthread_key_create(&g_key, nullptr);
}

static void* worker(void* arg) {
    int add = (int)(long)arg;
    pthread_setspecific(g_key, (void*)(long)0x1234);
    pthread_mutex_lock(&g_mu);
    g_counter += add;
    g_ready = 1;
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return (void*)(long)(add * 2);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;

    std::vector<std::string> words = { "neko", "os", "pixel", "browser" };
    std::sort(words.begin(), words.end());

    std::map<std::string, int> counts;
    for (const std::string& w : words) counts[w] += 1;

    std::unordered_map<std::string, int> index;
    for (size_t i = 0; i < words.size(); ++i) index[words[i]] = (int)i;

    std::function<int(int)> twice = [](int x) { return x * 2; };
    auto shared = std::make_shared<std::string>("shared-ptr");
    std::optional<int> maybe = twice(21);
    std::variant<int, std::string> var = std::string("variant");
    std::string joined;
    std::string sep;
    for (const std::string& w : words) {
        joined += sep;
        joined += w;
        sep = ",";
    }

    std::printf("STL: sorted=%s counts=%zu index=%zu shared=%s maybe=%d variant=%s\n",
                joined.c_str(), counts.size(), index.size(), shared->c_str(),
                maybe.value_or(-1), std::get<std::string>(var).c_str());

    pthread_once(&g_once, once_init);
    pthread_once(&g_once, once_init);

    pthread_t th;
    int rc = pthread_create(&th, nullptr, worker, (void*)21);
    if (rc != 0) {
        std::printf("pthread_create failed: %d\n", rc);
        return 1;
    }
    pthread_mutex_lock(&g_mu);
    while (!g_ready) pthread_cond_wait(&g_cv, &g_mu);
    pthread_mutex_unlock(&g_mu);
    void* ret = nullptr;
    rc = pthread_join(th, &ret);
    std::printf("PTHREAD: once=%d counter=%d ret=%ld specific_ok=%d join=%d\n",
                g_once_count, g_counter, (long)ret,
                pthread_getspecific(g_key) != nullptr ? 1 : 0, rc);

    PolyBase* base = new PolyDerived();
    int rtti = rtti_probe(base);
    delete base;
    std::printf("RTTI: dynamic_cast result=%d\n", rtti);
    std::printf("BUILTINS: 128-bit div/mod + bit ops result=0x%x\n", builtins_probe());

    void* mem = mmap(nullptr, 65536, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        std::printf("MMAP: failed errno=%d\n", errno);
    } else {
        std::memset(mem, 0x5a, 65536);
        int munmap_rc = munmap(mem, 65536);
        std::printf("MMAP: 64KiB anonymous ok, munmap=%d\n", munmap_rc);
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        std::printf("SOCKET: failed errno=%d\n", errno);
    } else {
        int type = 0;
        socklen_t len = sizeof(type);
        int grc = getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len);
        std::printf("SOCKET: fd=%d type_get=%d(%s) getsockopt=%d\n", fd,
                    type == SOCK_STREAM ? 1 : 0, "stream", grc);
        close(fd);
    }

    return 0;
}

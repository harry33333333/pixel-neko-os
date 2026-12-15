#ifndef LITEHTML_PERF_H
#define LITEHTML_PERF_H

// Neko Browse v3: performance instrumentation (and its <chrono>/<iostream>
// dependencies) is only compiled when LITEHTML_ENABLE_PERF is defined. The
// libc++ build used on PXE has no iostream/locale, so normal builds only see
// the no-op macros below.
#ifdef LITEHTML_ENABLE_PERF

#include <unordered_map>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <iostream>

namespace litehtml
{
    // Collects render phase timings and plain event counts. The counters are written with the
    // LITEHTML_PERF_* macros below, which compile to nothing unless LITEHTML_ENABLE_PERF is defined.
    class perf
    {
        std::unordered_map<std::string_view, std::chrono::microseconds> m_counters;
        std::unordered_map<std::string_view, uint64_t>                  m_counts;

        bool m_started = false;

      public:
        void print_all()
        {
            std::cout << "=============Performance counters:" << std::endl;
            for(const auto& [name, duration] : m_counters)
            {
                std::cout << name << ": " << std::chrono::duration_cast<std::chrono::milliseconds>(duration).count()
                          << " ms" << std::endl;
            }
            for(const auto& [name, count] : m_counts)
            {
                std::cout << name << ": " << count << std::endl;
            }
            std::cout << "**********************************" << std::endl << std::endl;
        }

        void add_counter(const std::string_view name, const std::chrono::steady_clock::duration& time)
        {
            if(m_started)
            {
                m_counters[name] += std::chrono::duration_cast<std::chrono::microseconds>(time);
            }
        }

        void add_count(const std::string_view name, uint64_t count = 1)
        {
            if(m_started)
            {
                m_counts[name] += count;
            }
        }

        void reset()
        {
            m_counters.clear();
            m_counts.clear();
        }
        void start()
        {
            m_started = true;
        }
        void stop()
        {
            m_started = false;
        }

        static perf& instance()
        {
            static perf inst;
            return inst;
        }
    };

    class perf_counter
    {
        std::string_view m_name;

        std::chrono::time_point<std::chrono::steady_clock> m_start;

      public:
        perf_counter(const std::string_view name) :
            m_name(name),
            m_start(std::chrono::steady_clock::now())
        {
        }

        ~perf_counter()
        {
            auto end = std::chrono::steady_clock::now();
            perf::instance().add_counter(m_name, end - m_start);
        }
    };

    class perf_print
    {
      public:
        ~perf_print()
        {
            perf::instance().print_all();
        }
    };

} // namespace litehtml

#define LITEHTML_PERF_CAT2(a, b)  a##b
#define LITEHTML_PERF_CAT(a, b)   LITEHTML_PERF_CAT2(a, b)
#define LITEHTML_PERF_SCOPE(name) ::litehtml::perf_counter LITEHTML_PERF_CAT(litehtml_perf_counter_, __LINE__)(name)
#define LITEHTML_PERF_COUNT(name) ::litehtml::perf::instance().add_count(name)

#else

#define LITEHTML_PERF_SCOPE(name)
#define LITEHTML_PERF_COUNT(name)

#endif /* LITEHTML_ENABLE_PERF */

#endif // LITEHTML_PERF_H

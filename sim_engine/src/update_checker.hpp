#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace nsim {

struct UpdateNotice {
    bool available = false;
    std::string version; // release tag, e.g. "v0.3.5"
    std::string url;     // release page
    std::string notes;   // short release-note excerpt
};

// Compare "v0.3.5" / "0.3.5" style tags numerically, not lexicographically.
bool version_newer(const std::string &candidate, const std::string &current);

// One automatic GitHub Releases check per start. The HTTP work runs on a
// background thread; the caller polls finished() and picks up notice().
class UpdateChecker {
public:
    ~UpdateChecker();
    void start();
    bool finished() const { return finished_.load(std::memory_order_acquire); }
    UpdateNotice notice() const;

private:
    void run();

    std::thread worker_;
    std::atomic<bool> finished_{false};
    mutable std::mutex mutex_;
    UpdateNotice notice_;
};

} // namespace nsim

#pragma once

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace arena
{
  // A depleted bucket must stay depleted until time, never another request,
  // replenishes it. When the bounded table is full, buckets that have already
  // refilled are dropped (they carry no debt, so nothing is forgiven); if every
  // bucket still owes tokens, new identities fail closed.
  class HttpRateLimiter
  {
  public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t maxBuckets = 4096;

    void configure(double burst, double refill, std::vector<std::string> benchmarkIps = {}, double benchmarkBurst = 0.0, double benchmarkRefill = 0.0)
    {
      std::lock_guard<std::mutex> lock(mutex_);
      burst_ = std::max(1.0, burst);
      refill_ = std::max(0.1, refill);
      benchmarkIps_ = std::move(benchmarkIps);
      benchmarkBurst_ = std::max(burst_, benchmarkBurst);
      benchmarkRefill_ = std::max(refill_, benchmarkRefill);
      buckets_.clear();
      lastCleanup_ = {};
      lastEviction_ = {};
    }

    bool allow(const std::string &key, Clock::time_point now = Clock::now())
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (now - lastCleanup_ >= std::chrono::minutes(1))
      {
        for (auto it = buckets_.begin(); it != buckets_.end();)
        {
          if (now - it->second.lastRefill > std::chrono::minutes(10))
            it = buckets_.erase(it);
          else
            ++it;
        }
        lastCleanup_ = now;
      }
      const bool benchmark = std::find(benchmarkIps_.begin(), benchmarkIps_.end(), key) != benchmarkIps_.end();
      const double burst = benchmark ? benchmarkBurst_ : burst_;
      const double refill = benchmark ? benchmarkRefill_ : refill_;
      auto it = buckets_.find(key);
      if (it == buckets_.end())
      {
        if (buckets_.size() >= maxBuckets && now - lastEviction_ >= std::chrono::seconds(1))
        {
          evictRefilled(now);
          lastEviction_ = now;
        }
        if (buckets_.size() >= maxBuckets)
          return false;
        it = buckets_.emplace(key, Bucket{burst, now}).first;
      }
      auto &bucket = it->second;
      const double elapsed = std::max(0.0, std::chrono::duration<double>(now - bucket.lastRefill).count());
      bucket.tokens = std::min(burst, bucket.tokens + elapsed * refill);
      bucket.lastRefill = now;
      if (bucket.tokens < 1.0)
        return false;
      bucket.tokens -= 1.0;
      return true;
    }

  private:
    struct Bucket
    {
      double tokens;
      Clock::time_point lastRefill;
    };
    void evictRefilled(Clock::time_point now)
    {
      for (auto it = buckets_.begin(); it != buckets_.end();)
      {
        const double elapsed = std::chrono::duration<double>(now - it->second.lastRefill).count();
        if (it->second.tokens + elapsed * refill_ >= burst_)
          it = buckets_.erase(it);
        else
          ++it;
      }
    }

    std::mutex mutex_;
    std::unordered_map<std::string, Bucket> buckets_;
    Clock::time_point lastCleanup_{};
    Clock::time_point lastEviction_{};
    double burst_{180.0};
    double refill_{12.0};
    double benchmarkBurst_{180.0};
    double benchmarkRefill_{12.0};
    std::vector<std::string> benchmarkIps_;
  };
}

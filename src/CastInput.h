#pragma once
#include "Core.h"
#include <deque>
#include <mutex>

namespace core {
enum class CastAction { Back, Home, Recent, VolumeUp, VolumeDown, Pin };

// One sender per live cast. The UI only enqueues fixed keys and signals cancellation.
class CastInput {
  public:
    CastInput();
    ~CastInput();
    bool Post(CastAction action);
    void Stop();
    void Run(Session const &session, std::wstring const &serial,
             std::function<void(bool)> const &status);

  private:
    struct Pending {
        CastAction action;
        ULONGLONG time;
    };
    HANDLE wake, readable;
    std::atomic_bool stopped{false};
    std::mutex mutex;
    std::deque<Pending> keys;
};
} // namespace core

#pragma once

#include <Windows.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <vector>

namespace calibra::nr {
// A point in GPU progress: a present-queue frame, plus every completion token
// issued before the mark was taken. It is complete once both are.
struct Mark {
  uint64_t frame = 0u;
  uint64_t token = 0u;  // the newest token issued when the mark was taken; 0 = none
};

class QueueFences {
 public:
  virtual ~QueueFences() = default;
  // Signals `queue`'s fence to `value` on `queue`. False when the signal could not be issued.
  virtual bool Signal(ID3D12CommandQueue* queue, uint64_t value) = 0;
  // The value `queue`'s fence has reached; 0 for a queue never signalled.
  [[nodiscard]] virtual uint64_t Completed(ID3D12CommandQueue* queue) const = 0;
  // Device teardown only: waits up to `timeout` for `queue`'s fence to reach `value`.
  virtual bool Wait(ID3D12CommandQueue* queue, uint64_t value, std::chrono::milliseconds timeout) = 0;
};

class Timeline {
 public:
  using CompletedFn = std::function<uint64_t()>;
  using SignalFn = std::function<void(ID3D12CommandQueue*, uint64_t)>;
  using WaitFn = std::function<bool(uint64_t value, std::chrono::milliseconds timeout)>;

  static std::unique_ptr<Timeline> CreateD3D12(ID3D12Device* device);
  Timeline(CompletedFn completed, SignalFn signal, WaitFn wait);
  ~Timeline();
  Timeline(Timeline&& other) noexcept;
  Timeline& operator=(Timeline&&) = delete;
  Timeline(const Timeline&) = delete;
  Timeline& operator=(const Timeline&) = delete;

  // Installs the fences tokens are stamped with. Tokens stay outstanding until fences exist.
  void SetQueueFences(std::unique_ptr<QueueFences> fences);
  void SetTokenProbe(std::function<bool(uint64_t token)> probe);

  uint64_t BeginFrame(ID3D12CommandQueue* queue);
  [[nodiscard]] uint64_t CurrentFrame() const { return current_frame_.load(std::memory_order_acquire); }
  // The newest frame the GPU has passed (the instrumentation's lag is CurrentFrame minus this).
  [[nodiscard]] uint64_t CompletedFrame() const { return completed_(); }
  [[nodiscard]] bool IsComplete(uint64_t frame) const;
  [[nodiscard]] bool IsComplete(const Mark& mark) const;
  // The current frame and the newest token issued so far.
  [[nodiscard]] Mark MarkNow() const;
  // Waits for `frame` and for every token issued before this call.
  void ReleaseAfter(uint64_t frame, std::function<void()> release);
  void ReleaseAfter(const Mark& mark, std::function<void()> release);
  // Runs releases whose mark completed. Never blocks.
  void Poll();
  // Device teardown only: signal the current frame on the last queue, stamp every submitted token,
  // wait for all of it within `timeout` in total, then run every pending release regardless.
  void Flush(std::chrono::milliseconds timeout);
  [[nodiscard]] std::string_view WaitIdle(std::chrono::milliseconds timeout);
  [[nodiscard]] size_t PendingCount() const { return pending_.size(); }

  [[nodiscard]] uint64_t IssueToken(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  // `tokens`' list was submitted to `queue` (native) by thread `thread_id`. ReShade raises
  // execute_command_list before the native ExecuteCommandLists, so nothing is signalled yet.
  void Submit(std::span<const uint64_t> tokens, ID3D12CommandQueue* queue, uint32_t thread_id,
              std::chrono::steady_clock::time_point now);
  uint64_t Resubmit(uint64_t first_token, ID3D12CommandQueue* queue, uint32_t thread_id, std::chrono::steady_clock::time_point now);
  // `tokens`' list was reset or destroyed without being submitted: those tokens are complete.
  void Drop(std::span<const uint64_t> tokens);
  void StampThread(uint32_t thread_id);
  // At a present, from any thread: stamps submissions older than both AGED_SUBMISSION_TIME and AGED_SUBMISSION_FRAMES.
  void StampAged(std::chrono::steady_clock::time_point now);
  void ForgetQueue(ID3D12CommandQueue* queue);
  [[nodiscard]] size_t OutstandingTokens() const;
  // Cumulative counts of the tokens StampThread and StampAged stamped (a failed Signal stamps none), for the diagnostic log.
  [[nodiscard]] uint64_t ThreadStamps() const { return thread_stamps_.load(std::memory_order_relaxed); }
  [[nodiscard]] uint64_t AgedStamps() const { return aged_stamps_.load(std::memory_order_relaxed); }
  // DLSS-stage NR tokens identify queues for StageQueueOtherThan and StageWorkDone; callers gate other queues through completion checks without GPU waits.
  // Marking an already-submitted token records its queue immediately; Resubmit also marks the fresh token on its queue.
  void MarkStageToken(uint64_t token);
  // The first queue other than `queue` a marked token's list was submitted to, ever; null when none was.
  [[nodiscard]] ID3D12CommandQueue* StageQueueOtherThan(ID3D12CommandQueue* queue) const;
  [[nodiscard]] bool StageWorkDone(uint64_t through, ID3D12CommandQueue* queue) const;
  // Split chain (Vulkan): whether `token` alone is complete (TokensComplete for one token): pruned, dropped or never issued here, its event set
  // (a probe's), or its stamp passed on its queue. Never waits.
  [[nodiscard]] bool TokenComplete(uint64_t token) const;

 private:
  struct Pending {
    Mark mark;
    std::function<void()> release;
  };
  struct Token {
    enum class State : uint8_t {
      RECORDED,
      SUBMITTED,
      STAMPED,
    };
    State state = State::RECORDED;
    ID3D12CommandQueue* queue = nullptr;
    uint32_t thread_id = 0u;
    std::chrono::steady_clock::time_point issue_time;  // set by IssueToken; the stuck-token check's age
    uint64_t submit_frame = 0u;
    std::chrono::steady_clock::time_point submit_time;
    uint64_t fence_value = 0u;
    bool stage = false;  // split chain: MarkStageToken's
  };

  [[nodiscard]] uint64_t LastToken() const;
  // True when every token with an id up to `through` is complete.
  [[nodiscard]] bool TokensComplete(uint64_t through) const;
  // With the token lock held: one Signal per queue for the SUBMITTED tokens `matches` accepts. Returns how many tokens it stamped.
  uint64_t StampLocked(const std::function<bool(const Token&)>& matches);

  CompletedFn completed_;
  SignalFn signal_;
  WaitFn wait_;
  ID3D12CommandQueue* last_queue_ = nullptr;
  std::atomic<uint64_t> current_frame_{0u};
  uint64_t signaled_ = 0u;
  std::deque<Pending> pending_;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  HANDLE event_ = nullptr;

  mutable std::shared_mutex tokens_mutex_;
  std::map<uint64_t, Token> tokens_;  // outstanding tokens by id
  uint64_t last_token_ = 0u;
  std::atomic<uint32_t> unstamped_{0u};  // SUBMITTED tokens: lets StampThread return without the lock
  std::atomic<uint64_t> thread_stamps_{0u};  // tokens StampThread stamped, cumulative
  std::atomic<uint64_t> aged_stamps_{0u};    // tokens StampAged stamped, cumulative
  std::unique_ptr<QueueFences> fences_;
  std::map<ID3D12CommandQueue*, uint64_t> queue_values_;  // the last value signalled on each queue's fence
  uint64_t switch_frame_ = 0u;
  uint64_t switch_barrier_ = 0u;
  struct Reexecution {
    uint64_t first_token = 0u;  // the list's first CaLibra token
    uint64_t fresh_token = 0u;  // this execution's own
  };
  std::vector<Reexecution> reexecutions_;      // guarded by tokens_mutex_; pruned by Poll once each fresh token completes
  std::atomic<bool> stuck_warned_{false};      // one stuck-token WARN per Timeline's lifetime (one per device)
  std::function<bool(uint64_t)> token_probe_;  // guarded by tokens_mutex_; empty on D3D12
  std::vector<ID3D12CommandQueue*> stage_queues_;
  // The first tokens of the newest lists submitted with a marked token (Resubmit's `first_token`), at most STAGE_LISTS of them.
  static constexpr size_t STAGE_LISTS = 64u;
  std::vector<uint64_t> stage_lists_;
};

}  // namespace calibra::nr

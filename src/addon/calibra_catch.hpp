#pragma once

#include <atomic>

#include "nr/log.hpp"

#define CALIBRA_CATCH(handler_name, default_return)                                                          \
  catch (...) {                                                                                             \
    static std::atomic<bool> logged = false;                                                                \
    if (!logged.exchange(true)) {                                                                           \
      calibra::nr::Log(calibra::nr::LogLevel::ERR,                                                            \
                      handler_name " threw an exception; the event was ignored so the game keeps running"); \
    }                                                                                                       \
    return default_return;                                                                                  \
  }

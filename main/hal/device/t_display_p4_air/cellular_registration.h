#pragma once

#include <charconv>
#include <string>
#include <string_view>

#include "hal/providers/cellular_provider.h"

namespace lilygo_box::hal::cellular_registration {

class Monitor {
 public:
  explicit Monitor(CellularStatus& status) : status_(status) {}

  bool Observe(std::string_view bytes, int64_t now_us,
      bool registration_query = false) {
    bool query_seen = false;
    while (!bytes.empty()) {
      const size_t end = bytes.find_first_of("\r\n");
      const auto fragment = bytes.substr(0, end);
      if (!discard_line_) {
        if (partial_line_.size() + fragment.size() <= kMaxLineLength) {
          partial_line_.append(fragment);
        } else {
          discard_line_ = true;
        }
      }
      if (end == std::string_view::npos) {
        break;
      }
      if (!discard_line_) {
        query_seen |= ObserveLine(partial_line_, now_us, registration_query);
        if (registration_query && Trim(partial_line_) == "OK") {
          registration_query = false;
        }
      }
      partial_line_.clear();
      discard_line_ = false;
      bytes.remove_prefix(end + 1);
    }
    return query_seen;
  }

  bool TakeExtraSearchRequest(int64_t query_started_us) {
    if (search_done_us_ == 0 ||
        query_started_us < search_done_us_ + kSearchDoneSettleUs ||
        status_.registration_outcome != CellularRegistrationState::kUnknown) {
      return false;
    }
    search_done_us_ = 0;
    if (!can_request_extra_search_) {
      return false;
    }
    ++status_.extra_search_requests;
    return true;
  }

 private:
  static constexpr size_t kMaxLineLength = 256;
  static constexpr int64_t kSearchDoneSettleUs = 100'000;

  static std::string_view Trim(std::string_view text) {
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
      return {};
    }
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
  }

  static bool ParseNumber(std::string_view text, int& value) {
    text = Trim(text);
    if (text.empty()) {
      return false;
    }
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && value >= 0;
  }

  static CellularRegistrationState ToState(int value) {
    switch (value) {
      case 0:
        return CellularRegistrationState::kNotRegistered;
      case 1:
        return CellularRegistrationState::kRegisteredHome;
      case 2:
        return CellularRegistrationState::kSearching;
      case 3:
        return CellularRegistrationState::kDenied;
      case 5:
        return CellularRegistrationState::kRegisteredRoaming;
      default:
        return CellularRegistrationState::kUnknown;
    }
  }

  bool ObserveLine(std::string_view line, int64_t now_us,
      bool registration_query) {
    if (status_.search_started_us == 0) {
      return false;
    }
    line = Trim(line);
    constexpr std::string_view kRegistrationPrefix = "+CEREG:";
    constexpr std::string_view kModemEventPrefix = "%MDMEV:";
    if (line.compare(0, kModemEventPrefix.size(), kModemEventPrefix) == 0) {
      if (status_.registration_outcome == CellularRegistrationState::kUnknown &&
          Trim(line.substr(kModemEventPrefix.size())) == "SEARCH STATUS 2") {
        search_done_us_ = now_us;
      }
      return false;
    }
    if (line.compare(0, kRegistrationPrefix.size(), kRegistrationPrefix) != 0) {
      return false;
    }
    line.remove_prefix(kRegistrationPrefix.size());
    const size_t separator = line.find(',');
    int registration = 0;
    if (separator == std::string_view::npos) {
      if (!ParseNumber(line, registration)) {
        return false;
      }
    } else {
      int mode = 0;
      const auto fields = line.substr(separator + 1);
      if (!registration_query ||
          !ParseNumber(line.substr(0, separator), mode) || mode > 5 ||
          !ParseNumber(fields.substr(0, fields.find(',')), registration)) {
        return false;
      }
    }

    status_.registration = ToState(registration);
    can_request_extra_search_ = registration == 0 || registration == 4;
    if ((registration == 1 || registration == 3 || registration == 5) &&
        status_.registration_outcome == CellularRegistrationState::kUnknown) {
      status_.registration_outcome = status_.registration;
      status_.registration_finished_us = now_us;
      search_done_us_ = 0;
    }
    return separator != std::string_view::npos;
  }

  CellularStatus& status_;
  std::string partial_line_;
  bool discard_line_ = false;
  bool can_request_extra_search_ = false;
  int64_t search_done_us_ = 0;
};

}  // namespace lilygo_box::hal::cellular_registration

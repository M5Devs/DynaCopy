// Retry policy and interruptible wait tests (simulated transient failures).
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>

#include "dynacopy/retry.h"
#include "test_support.h"

using dynacopy::Error;
using dynacopy::ErrorCode;
using dynacopy::RetryPolicy;
using dynacopy::interruptible_wait;
using dynacopy::is_transient_error;
using dynacopy::run_with_retries;

int main() {
    TEST_BEGIN("retry");

    CHECK(is_transient_error(ErrorCode::Busy));
    CHECK(!is_transient_error(ErrorCode::NotFound));
    CHECK(!is_transient_error(ErrorCode::Cancelled));

    {
        int attempts = 0;
        Error last;
        RetryPolicy policy;
        policy.retries = 3;
        policy.wait_ms = 0;
        const bool ok = run_with_retries(
            policy,
            [&attempts](Error& err) {
                ++attempts;
                if (attempts < 3) {
                    err.code = ErrorCode::Busy;
                    return false;
                }
                return true;
            },
            [] { return false; }, [] { return true; }, last);
        CHECK(ok);
        CHECK_EQ(attempts, 3);
        CHECK(last.ok());
    }

    {
        int attempts = 0;
        Error last;
        RetryPolicy policy;
        policy.retries = 2;
        policy.wait_ms = 0;
        const bool ok = run_with_retries(
            policy,
            [&attempts](Error& err) {
                ++attempts;
                err.code = ErrorCode::Busy;
                return false;
            },
            [] { return false; }, [] { return true; }, last);
        CHECK(!ok);
        CHECK_EQ(attempts, 3);
        CHECK(last.code == ErrorCode::Busy);
    }

    {
        int attempts = 0;
        Error last;
        RetryPolicy policy;
        policy.retries = 5;
        policy.wait_ms = 0;
        const bool ok = run_with_retries(
            policy,
            [&attempts](Error& err) {
                ++attempts;
                err.code = ErrorCode::NotFound;
                return false;
            },
            [] { return false; }, [] { return true; }, last);
        CHECK(!ok);
        CHECK_EQ(attempts, 1);
        CHECK(last.code == ErrorCode::NotFound);
    }

    {
        bool cancel = false;
        int attempts = 0;
        Error last;
        RetryPolicy policy;
        policy.retries = 5;
        policy.wait_ms = 50;
        const bool ok = run_with_retries(
            policy,
            [&attempts, &cancel](Error& err) {
                ++attempts;
                err.code = ErrorCode::Busy;
                cancel = true;  // request cancellation during the retry wait
                return false;
            },
            [&cancel] { return cancel; }, [] { return true; }, last);
        CHECK(!ok);
        CHECK_EQ(attempts, 1);
        CHECK(last.code == ErrorCode::Cancelled);
    }

    {
        CHECK(interruptible_wait(0, [] { return false; }, [] { return true; }));
        CHECK(!interruptible_wait(0, [] { return true; }, [] { return true; }));
        CHECK(!interruptible_wait(1000, [] { return false; }, [] { return false; }));
    }

    TEST_END("retry");
}

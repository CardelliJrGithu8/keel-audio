#include <keel/base/result.hpp>
#include <keel/testing/test.hpp>

#include <memory>
#include <string_view>

using namespace keel::base;

namespace {

Status mayFail(bool fail) noexcept {
    if (fail) {
        return baseError(BaseError::InvalidArgument, "bad argument");
    }
    return Status::success();
}

Result<int> compute(bool fail) noexcept {
    KEEL_TRY(mayFail(fail));
    return 42;
}

} // namespace

KEEL_TEST(status_default_is_success) {
    const Status status;
    KEEL_CHECK(status.ok());
    KEEL_CHECK(static_cast<bool>(status));
    KEEL_CHECK(!status.error().isSet());
}

KEEL_TEST(status_carries_error) {
    const Status status = baseError(BaseError::Io, "io failed");
    KEEL_CHECK(!status.ok());
    KEEL_CHECK(status.error().domain == Domain::Base);
    KEEL_CHECK_EQ(status.error().code, static_cast<uint32_t>(BaseError::Io));
    KEEL_CHECK_EQ(std::string_view{status.error().message}, std::string_view{"io failed"});
}

KEEL_TEST(result_holds_value_or_error) {
    Result<int> value = 7;
    KEEL_REQUIRE(value.ok());
    KEEL_CHECK_EQ(value.value(), 7);
    KEEL_CHECK_EQ(value.valueOr(-1), 7);

    const Result<int> failure = baseError(BaseError::NotFound, "missing");
    KEEL_CHECK(!failure.ok());
    KEEL_CHECK_EQ(failure.valueOr(-1), -1);
    KEEL_CHECK_EQ(failure.error().code, static_cast<uint32_t>(BaseError::NotFound));
    KEEL_CHECK(!failure.status().ok());
}

KEEL_TEST(try_propagates_errors) {
    const Result<int> ok = compute(false);
    KEEL_REQUIRE(ok.ok());
    KEEL_CHECK_EQ(ok.value(), 42);

    const Result<int> bad = compute(true);
    KEEL_CHECK(!bad.ok());
    KEEL_CHECK_EQ(bad.error().code, static_cast<uint32_t>(BaseError::InvalidArgument));
}

KEEL_TEST(result_of_move_only_type) {
    Result<std::unique_ptr<int>> result = std::make_unique<int>(5);
    KEEL_REQUIRE(result.ok());
    std::unique_ptr<int> moved = std::move(result).value();
    KEEL_REQUIRE(moved != nullptr);
    KEEL_CHECK_EQ(*moved, 5);
}

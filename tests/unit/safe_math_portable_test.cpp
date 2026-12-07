// The portable overflow checks in include/naab/safe_math.h against the
// compiler's own builtins. MSVC has no __builtin_*_overflow, so an MSVC build
// uses naab::math::portable; this test (GCC/Clang only, where the builtins
// are the oracle) is what says the portable versions decide the same. Every
// pair of 8-bit values exhaustively, and edge values plus a fixed-seed sample
// for the wider types. A test that never compares cannot fail: each case
// counts what it compared and the overflows it saw, and both must be > 0.
//
// Kill table (observed 2026-12-07, GCC, each mutant one run of this suite):
//   M1 signed multiply, both negative: bound lo / a for hi / a
//        -> Int8Exhaustive Int16 Int32 Int64
//   M2 unsigned add never overflows
//        -> Uint8Exhaustive Uint16 Uint32 Uint64 SizeT
#include <gtest/gtest.h>

#include "naab/safe_math.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)

namespace {

struct Counts {
    long compared = 0;
    long overflowed = 0;
};

template <typename T>
void checkPair(T a, T b, Counts& n) {
    using naab::math::portable::addOverflow;
    using naab::math::portable::mulOverflow;
    using naab::math::portable::subOverflow;
    T want = 0, got = 0;
    bool w = __builtin_add_overflow(a, b, &want);
    bool g = addOverflow(a, b, &got);
    ASSERT_EQ(w, g) << "add " << +a << " " << +b;
    if (!w) ASSERT_EQ(want, got) << "add " << +a << " " << +b;
    n.overflowed += w;
    w = __builtin_sub_overflow(a, b, &want);
    g = subOverflow(a, b, &got);
    ASSERT_EQ(w, g) << "sub " << +a << " " << +b;
    if (!w) ASSERT_EQ(want, got) << "sub " << +a << " " << +b;
    n.overflowed += w;
    w = __builtin_mul_overflow(a, b, &want);
    g = mulOverflow(a, b, &got);
    ASSERT_EQ(w, g) << "mul " << +a << " " << +b;
    if (!w) ASSERT_EQ(want, got) << "mul " << +a << " " << +b;
    n.overflowed += w;
    n.compared += 3;
}

template <typename T>
void exhaustive() {
    Counts n;
    for (int a = std::numeric_limits<T>::min(); a <= std::numeric_limits<T>::max(); ++a)
        for (int b = std::numeric_limits<T>::min(); b <= std::numeric_limits<T>::max(); ++b) {
            checkPair<T>(static_cast<T>(a), static_cast<T>(b), n);
            if (::testing::Test::HasFatalFailure()) return;
        }
    EXPECT_EQ(n.compared, 3L * 256 * 256);
    EXPECT_GT(n.overflowed, 0);
}

template <typename T>
void edgesAndSample() {
    const T hi = std::numeric_limits<T>::max();
    const T lo = std::numeric_limits<T>::min();
    std::vector<T> v = {0, 1, 2, 3, static_cast<T>(hi / 2), static_cast<T>(hi / 2 + 1),
                        static_cast<T>(hi - 1), hi, lo, static_cast<T>(lo + 1)};
    if (std::numeric_limits<T>::is_signed) {
        for (T x : {T(-1), T(-2), T(-3), static_cast<T>(lo / 2), static_cast<T>(lo / 2 - 1)})
            v.push_back(x);
    }
    // Near the square root of the range, where a product first overflows.
    const T r = static_cast<T>(T(1) << (std::numeric_limits<T>::digits / 2));
    for (T x : {static_cast<T>(r - 1), r, static_cast<T>(r + 1)}) {
        v.push_back(x);
        if (std::numeric_limits<T>::is_signed) v.push_back(static_cast<T>(-x));
    }
    std::mt19937_64 rng(20261207);
    for (int i = 0; i < 2000; ++i) v.push_back(static_cast<T>(rng()));
    Counts n;
    for (T a : v)
        for (T b : v) {
            checkPair(a, b, n);
            if (::testing::Test::HasFatalFailure()) return;
        }
    EXPECT_EQ(n.compared, 3L * static_cast<long>(v.size() * v.size()));
    EXPECT_GT(n.overflowed, 0);
}

}  // namespace

TEST(SafeMathPortable, Int8Exhaustive) { exhaustive<std::int8_t>(); }
TEST(SafeMathPortable, Uint8Exhaustive) { exhaustive<std::uint8_t>(); }
TEST(SafeMathPortable, Int16) { edgesAndSample<std::int16_t>(); }
TEST(SafeMathPortable, Uint16) { edgesAndSample<std::uint16_t>(); }
TEST(SafeMathPortable, Int32) { edgesAndSample<std::int32_t>(); }
TEST(SafeMathPortable, Uint32) { edgesAndSample<std::uint32_t>(); }
TEST(SafeMathPortable, Int64) { edgesAndSample<std::int64_t>(); }
TEST(SafeMathPortable, Uint64) { edgesAndSample<std::uint64_t>(); }
TEST(SafeMathPortable, SizeT) { edgesAndSample<std::size_t>(); }

// The functions callers use still throw where the builtins say overflow.
TEST(SafeMathPortable, CallersStillThrow) {
    EXPECT_THROW(naab::math::safeAdd<std::int32_t>(std::numeric_limits<std::int32_t>::max(), 1),
                 naab::math::OverflowException);
    EXPECT_THROW(naab::math::safeSub<std::uint32_t>(0, 1), naab::math::UnderflowException);
    EXPECT_THROW(naab::math::safeMul<std::int64_t>(std::numeric_limits<std::int64_t>::min(), -1),
                 naab::math::OverflowException);
    EXPECT_THROW(naab::math::safeSizeCalc(std::numeric_limits<std::size_t>::max(), 2),
                 naab::math::OverflowException);
    EXPECT_EQ(naab::math::safeMul<std::int32_t>(-46340, 46340), -2147395600);
    EXPECT_EQ(naab::math::safeSizeCalc(1024, 1024), 1048576u);
}

#endif

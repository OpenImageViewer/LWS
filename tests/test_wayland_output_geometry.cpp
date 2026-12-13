#ifdef LWS_PLATFORM_WAYLAND

    #include <catch2/catch_test_macros.hpp>
    #include <catch2/catch_approx.hpp>
    #include <LWS/source/Wayland/internal/WaylandOutputManager.hpp>

TEST_CASE("Wayland output bounds use compositor logical geometry", "[wayland][monitor]")
{
    using LWS::Point;
    using LWS::Size;
    using LWS::internal::CalculateWaylandOutputGeometry;

    SECTION("fractional scale uses the compositor dimensions instead of wl_output integer scale")
    {
        const auto geometry = CalculateWaylandOutputGeometry({1600, 900}, 2, false, {0, 0}, Point{0, 0},
                                                             Size{1280, 720});
        REQUIRE((geometry.bounds.GetCorner(LLUtils::TopLeft) == Point{0, 0}));
        REQUIRE((geometry.bounds.GetCorner(LLUtils::BottomRight) == Point{1280, 720}));
        REQUIRE(geometry.contentScale.x == Catch::Approx(1.25));
        REQUIRE(geometry.contentScale.y == Catch::Approx(1.25));
    }

    SECTION("logical origin and size take precedence over physical geometry")
    {
        const auto geometry = CalculateWaylandOutputGeometry({1600, 900}, 2, false, {1600, 0}, Point{1280, 0},
                                                             Size{1280, 720});
        REQUIRE((geometry.bounds.GetCorner(LLUtils::TopLeft) == Point{1280, 0}));
        REQUIRE((geometry.bounds.GetCorner(LLUtils::BottomRight) == Point{2560, 720}));
    }

    SECTION("fractional scale stays aligned with rotated output axes")
    {
        const auto geometry = CalculateWaylandOutputGeometry({1600, 900}, 2, true, {0, 0}, Point{0, 0},
                                                             Size{720, 1280});
        REQUIRE((geometry.bounds.GetCorner(LLUtils::BottomRight) == Point{720, 1280}));
        REQUIRE(geometry.contentScale.x == Catch::Approx(1.25));
        REQUIRE(geometry.contentScale.y == Catch::Approx(1.25));
    }

    SECTION("integer wl_output scale remains the fallback when logical dimensions are unavailable")
    {
        const auto geometry = CalculateWaylandOutputGeometry({1600, 900}, 2, false, {0, 0}, std::nullopt, std::nullopt);
        REQUIRE((geometry.bounds.GetCorner(LLUtils::BottomRight) == Point{800, 450}));
        REQUIRE(geometry.contentScale.x == Catch::Approx(2.0));
        REQUIRE(geometry.contentScale.y == Catch::Approx(2.0));
    }

    SECTION("integer-scale fallback rotates physical dimensions and clamps invalid scale")
    {
        const auto geometry = CalculateWaylandOutputGeometry({1600, 900}, 0, true, {0, 0}, std::nullopt, std::nullopt);
        REQUIRE((geometry.bounds.GetCorner(LLUtils::BottomRight) == Point{900, 1600}));
        REQUIRE(geometry.contentScale.x == Catch::Approx(1.0));
        REQUIRE(geometry.contentScale.y == Catch::Approx(1.0));
    }
}

TEST_CASE("Wayland output completion follows negotiated xdg-output version", "[wayland][monitor][protocol]")
{
    using LWS::internal::IsAuthoritativeWaylandOutputCompletion;
    using LWS::internal::WaylandOutputCompletion;

    CHECK(IsAuthoritativeWaylandOutputCompletion(false, 0, WaylandOutputCompletion::Core));
    CHECK_FALSE(IsAuthoritativeWaylandOutputCompletion(false, 0, WaylandOutputCompletion::Logical));
    CHECK(IsAuthoritativeWaylandOutputCompletion(true, 2, WaylandOutputCompletion::Logical));
    CHECK_FALSE(IsAuthoritativeWaylandOutputCompletion(true, 2, WaylandOutputCompletion::Core));
    CHECK(IsAuthoritativeWaylandOutputCompletion(true, 3, WaylandOutputCompletion::Core));
    CHECK_FALSE(IsAuthoritativeWaylandOutputCompletion(true, 3, WaylandOutputCompletion::Logical));
}

#endif

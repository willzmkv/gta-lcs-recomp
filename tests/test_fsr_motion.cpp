#include "test_harness.h"
#include "graphics/fsr/motion.h"

using namespace lcs::graphics::fsr;

namespace {
// An OpenGL camera at `eye` looking along +y, z up.
Mat4 camera(double ex, double ey, double ez) {
    const double n = 0.5, f = 1500.0, fy = 1.6;
    Mat4 p, v;
    const double pm[16] = {fy * 9 / 16, 0, 0, 0, 0, fy, 0, 0, 0, 0, -(f + n) / (f - n), -1, 0, 0, -2 * f * n / (f - n), 0};
    const double vm[16] = {1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, -ex, -ez, ey, 1};
    std::copy_n(pm, 16, p.m);
    std::copy_n(vm, 16, v.m);
    return p * v;
}
void clip(const Mat4& m, double x, double y, double z, double out[4]) {
    for (int k = 0; k < 4; ++k) out[k] = m.m[k] * x + m.m[4 + k] * y + m.m[8 + k] * z + m.m[12 + k];
}
} // namespace

LCS_TEST(quality_modes_have_amds_sizes) {
    EXPECT_EQ(render_size(3840, 0), 3840u);
    EXPECT_EQ(render_size(3840, 1), 2560u);
    EXPECT_EQ(render_size(3840, 2), 2258u);
    EXPECT_EQ(render_size(3840, 3), 1920u);
    EXPECT_EQ(render_size(3840, 4), 1280u);
}

LCS_TEST(jitter_stays_inside_the_pixel_and_averages_to_its_centre) {
    float x = 0.0f, y = 0.0f;
    for (uint64_t i = 0; i < 18; ++i) {
        const Jitter j = jitter_of(i, 1);
        EXPECT_TRUE(std::fabs(j.x) <= 0.5f && std::fabs(j.y) <= 0.5f);
        x += j.x / 18;
        y += j.y / 18;
    }
    EXPECT_TRUE(std::fabs(x) < 0.05f && std::fabs(y) < 0.05f);
}

LCS_TEST(a_pixel_goes_back_to_where_the_last_camera_saw_it) {
    const Camera now = Camera::from(camera(1200, -4, 6)), then = Camera::from(camera(1199.5, -5, 6.1));
    EXPECT_TRUE(now.valid && then.valid);
    Mat4 inv;
    EXPECT_TRUE(invert(now.view_projection, inv));
    const Mat4 back = then.view_projection * inv;
    double a[4], b[4], c[4];
    clip(now.view_projection, 1203, 120, 7, a);
    clip(then.view_projection, 1203, 120, 7, b);
    clip(back, a[0] / a[3], a[1] / a[3], a[2] / a[3], c);
    EXPECT_TRUE(a[2] / a[3] > 0.0 && a[2] / a[3] < 1.0);
    EXPECT_TRUE(std::fabs(c[0] / c[3] - b[0] / b[3]) < 1e-9);
    EXPECT_TRUE(std::fabs(c[1] / c[3] - b[1] / b[3]) < 1e-9);
}

LCS_TEST(the_camera_and_its_lens_are_read_from_the_matrices) {
    const Camera c = Camera::from(camera(1200, -4, 6));
    EXPECT_TRUE(std::fabs(c.eye[0] - 1200) < 1e-6 && std::fabs(c.eye[1] + 4) < 1e-6 && std::fabs(c.eye[2] - 6) < 1e-6);
    EXPECT_TRUE(c.ahead[1] > 0.999);
    Lens l;
    EXPECT_TRUE(lens_of(c, l));
    EXPECT_TRUE(std::fabs(l.near_m - 0.5f) < 1e-3f && std::fabs(l.far_m - 1500.0f) < 5.0f);
    EXPECT_TRUE(std::fabs(l.fov_y - 2.0f * std::atan(1.0f / 1.6f)) < 1e-4f);
    EXPECT_FALSE(is_cut(c, Camera::from(camera(1201, -5, 6))));
    EXPECT_TRUE(is_cut(c, Camera::from(camera(1300, -4, 6))));
}

LCS_TEST(wheels_of_a_fast_car_keep_their_places) {
    MoverHistory h;
    // Wheels 2.6 m apart along the way, moving 2 m a frame: the nearest of the last frame is another wheel.
    for (int frame = 0; frame < 4; ++frame) {
        uint32_t index[3];
        for (int wheel = 0; wheel < 3; ++wheel) {
            const double pos[3] = {0.0, wheel * 2.6 + frame * 2.0, 0.0};
            const float tag = static_cast<float>(wheel * 100 + frame);
            index[wheel] = h.add(7, pos, &tag, 1);
        }
        h.match();
        for (int wheel = 0; wheel < 3; ++wheel) {
            const float* found = h.before(index[wheel]);
            if (frame == 0) EXPECT_TRUE(found == nullptr);
            else EXPECT_TRUE(found && *found == static_cast<float>(wheel * 100 + frame - 1));
        }
        h.next_frame();
    }
    const double far_away[3] = {500, 0, 0}, near_by[3] = {0, 8, 0};
    const float tag = 1.0f;
    const uint32_t a = h.add(7, far_away, &tag, 1), b = h.add(8, near_by, &tag, 1), c = h.add(7, near_by, &tag, 1);
    h.match();
    EXPECT_TRUE(h.before(a) == nullptr && h.before(b) == nullptr && h.before(c) != nullptr);
}

LCS_TEST(a_moved_origin_is_not_a_cut) {
    MoverHistory h;
    const auto put = [&](uint64_t mesh, double x, double y, double ox, double oy) {
        float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, static_cast<float>(x - ox), static_cast<float>(y - oy), 5, 1};
        const double pos[3] = {m[12], m[13], m[14]};
        return h.add(mesh, pos, m, 16);
    };
    const auto frame = [&](double ox, double oy, double car) {
        for (uint64_t i = 0; i < 8; ++i) put(i, 100.0 + i * 7, 40.0 - i * 3, ox, oy); // things that stand
        for (int i = 0; i < 4; ++i) put(50, 80.0 + i, 0, ox, oy);                     // many of one
        return put(99, car, 20, ox, oy);                                              // and a car
    };
    frame(0, 0, 90);
    h.match();
    h.next_frame();
    const uint32_t car = frame(50, -100, 91);
    double step[3];
    EXPECT_TRUE(h.common_step(step));
    EXPECT_TRUE(step[0] == -50.0 && step[1] == 100.0 && step[2] == 0.0);
    h.move_last_frame(step);
    h.match();
    EXPECT_TRUE(h.before(car) && h.before(car)[12] == 40.0f && h.now(car)[12] == 41.0f);

    const Camera then = Camera::from(camera(120, -4, 6)), now = Camera::from(camera(70.5, 96, 6));
    EXPECT_TRUE(is_cut(now, then));
    const Camera moved = then.moved(step);
    EXPECT_FALSE(is_cut(now, moved));
    double a[4], b[4];
    clip(then.view_projection, 123, 60, 7, a);
    clip(moved.view_projection, 73, 160, 7, b);
    EXPECT_TRUE(std::fabs(a[0] / a[3] - b[0] / b[3]) < 1e-9 && std::fabs(a[2] / a[3] - b[2] / b[3]) < 1e-9);
}

int main() {
    return ::lcs::test::run_all();
}

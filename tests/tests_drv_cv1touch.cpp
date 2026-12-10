// Copyright 2026, michaelkrauty
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Tests for the cv1touch driver against a stand-in cv1touchd.
 * @author Michael Krautkramer
 */

#include "xrt/xrt_device.h"
#include "xrt/xrt_space.h"
#include "xrt/xrt_system.h"
#include "xrt/xrt_tracking.h"

#include "math/m_api.h"
#include "os/os_time.h"
#include "util/u_device.h"
#include "util/u_time.h"

#include "cv1touch/cv1touch_interface.h"
#include "cv1touch/cv1touch_shm.h"

#include "target_builder_helpers.h"

#include "catch_amalgamated.hpp"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using Catch::Approx;

namespace {

std::string
shm_name()
{
	return "/cv1touch-test-" + std::to_string(getpid());
}

//! Owns the shared memory as cv1touchd does and answers its control socket.
struct FakeDaemon
{
	std::string shm_obj;
	std::string runtime_dir;
	std::string socket_path;
	cv1t_shm *shm = nullptr;
	int listen_fd = -1;
	std::thread server;
	std::mutex mutex;
	std::vector<std::string> lines;

	FakeDaemon()
	{
		shm_obj = shm_name();
		char dir[] = "/tmp/cv1touch-test-XXXXXX";
		REQUIRE(mkdtemp(dir) != nullptr);
		runtime_dir = dir;
		REQUIRE(mkdir((runtime_dir + "/cv1touch").c_str(), 0700) == 0);
		socket_path = runtime_dir + "/cv1touch/control.sock";
		setenv("CV1TOUCH_SHM_NAME", shm_obj.c_str(), 1);
		setenv("XDG_RUNTIME_DIR", runtime_dir.c_str(), 1);

		shm_unlink(shm_obj.c_str());
		int fd = shm_open(shm_obj.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
		REQUIRE(fd >= 0);
		REQUIRE(ftruncate(fd, sizeof(cv1t_shm)) == 0);
		void *ptr = mmap(nullptr, sizeof(cv1t_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		close(fd);
		REQUIRE(ptr != MAP_FAILED);
		shm = static_cast<cv1t_shm *>(ptr);
		shm->version = CV1T_SHM_VERSION;
		shm->size = sizeof(cv1t_shm);
		shm->generation = 0x1234;
		heartbeat();
		__atomic_store_n(&shm->magic, CV1T_SHM_MAGIC, __ATOMIC_RELEASE);

		listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		REQUIRE(listen_fd >= 0);
		sockaddr_un addr = {};
		addr.sun_family = AF_UNIX;
		snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path.c_str());
		REQUIRE(bind(listen_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
		REQUIRE(listen(listen_fd, 8) == 0);
		server = std::thread([this] { serve(); });
	}

	~FakeDaemon()
	{
		shutdown(listen_fd, SHUT_RDWR);
		server.join();
		close(listen_fd);
		munmap(shm, sizeof(cv1t_shm));
		shm_unlink(shm_obj.c_str());
		unlink(socket_path.c_str());
		rmdir((runtime_dir + "/cv1touch").c_str());
		rmdir(runtime_dir.c_str());
	}

	void
	serve()
	{
		for (;;) {
			int c = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
			if (c < 0) {
				return;
			}
			std::string line;
			char ch;
			while (read(c, &ch, 1) == 1 && ch != '\n') {
				line += ch;
			}
			{
				std::lock_guard<std::mutex> lock(mutex);
				lines.push_back(line);
			}
			(void)!write(c, "ok\n", 3);
			close(c);
		}
	}

	void
	heartbeat()
	{
		__atomic_store_n(&shm->heartbeat_host_ns, (uint64_t)os_monotonic_get_ns(), __ATOMIC_RELEASE);
	}

	void
	publish(int hand, const cv1t_controller_state &st)
	{
		cv1t_slot &slot = shm->hands[hand];
		__atomic_store_n(&slot.seq, slot.seq + 1, __ATOMIC_RELAXED);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		memcpy(&slot.state, &st, sizeof(st));
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		__atomic_store_n(&slot.seq, slot.seq + 1, __ATOMIC_RELAXED);
		heartbeat();
	}

	std::vector<std::string>
	wait_lines(size_t count)
	{
		for (int i = 0; i < 200; i++) {
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (lines.size() >= count) {
					return lines;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		std::lock_guard<std::mutex> lock(mutex);
		return lines;
	}
};

constexpr float kHalfSqrt2 = 0.70710678f;

//! A connected controller turned 90 degrees about +X, moving and spinning.
cv1t_controller_state
make_state(int64_t sample_ns)
{
	cv1t_controller_state st = {};
	st.sample_host_ns = (uint64_t)sample_ns;
	st.received_host_ns = (uint64_t)sample_ns;
	st.publish_host_ns = (uint64_t)sample_ns;
	st.last_position_fix_host_ns = (uint64_t)sample_ns;
	st.orient[0] = kHalfSqrt2;
	st.orient[3] = kHalfSqrt2;
	st.pos[0] = 0.1f;
	st.pos[1] = 1.2f;
	st.pos[2] = -0.3f;
	st.lin_vel[0] = 0.5f;
	st.ang_vel[1] = 1.0f;
	st.gyro_bias[1] = 0.25f;
	st.trigger = 0.75f;
	st.grip = 0.5f;
	st.stick[0] = -0.25f;
	st.stick[1] = 0.5f;
	st.flags = CV1T_FLAG_CALIBRATED | CV1T_FLAG_CONNECTED | CV1T_FLAG_POSITION;
	st.battery_percent = 80;
	return st;
}

//! A connected stationary controller at the origin with identity orientation.
cv1t_controller_state
make_identity_state(int64_t sample_ns)
{
	cv1t_controller_state st = {};
	st.sample_host_ns = (uint64_t)sample_ns;
	st.received_host_ns = (uint64_t)sample_ns;
	st.publish_host_ns = (uint64_t)sample_ns;
	st.last_position_fix_host_ns = (uint64_t)sample_ns;
	st.orient[3] = 1.0f;
	st.flags = CV1T_FLAG_CALIBRATED | CV1T_FLAG_CONNECTED | CV1T_FLAG_POSITION;
	st.battery_percent = 80;
	return st;
}

xrt_input *
find_input(xrt_device *xdev, xrt_input_name name)
{
	for (size_t i = 0; i < xdev->input_count; i++) {
		if (xdev->inputs[i].name == name) {
			return &xdev->inputs[i];
		}
	}
	FAIL("missing input " << name);
	return nullptr;
}

bool
pressed(xrt_device *xdev, xrt_input_name name)
{
	return find_input(xdev, name)->value.boolean;
}

xrt_space_relation
pose_of(xrt_device *xdev, xrt_input_name name, int64_t at_ns)
{
	xrt_space_relation rel = XRT_SPACE_RELATION_ZERO;
	REQUIRE(xrt_device_get_tracked_pose(xdev, name, at_ns, &rel) == XRT_SUCCESS);
	return rel;
}

xrt_space_relation
pose(xrt_device *xdev, int64_t at_ns)
{
	return pose_of(xdev, XRT_INPUT_TOUCH_GRIP_POSE, at_ns);
}

constexpr uint32_t kAllTracked = (uint32_t)XRT_SPACE_RELATION_BITMASK_ALL;
constexpr uint32_t kHeld =
    (uint32_t)XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | (uint32_t)XRT_SPACE_RELATION_POSITION_VALID_BIT;

//! A builder that finds no devices of its own.
xrt_result_t
open_nothing(xrt_builder *xb,
             cJSON *config,
             xrt_prober *xp,
             xrt_tracking_origin *origin,
             xrt_system_devices *xsysd,
             xrt_frame_context *xfctx,
             t_builder_options *tbo)
{
	return XRT_SUCCESS;
}

void
dummy_device_destroy(xrt_device *xdev)
{
	u_device_free(xdev);
}

xrt_result_t
dummy_device_get_tracked_pose(xrt_device *xdev,
                              xrt_input_name name,
                              int64_t at_timestamp_ns,
                              xrt_space_relation *out_relation)
{
	*out_relation = XRT_SPACE_RELATION_ZERO;
	return XRT_SUCCESS;
}

xrt_device *
make_dummy_hand(xrt_tracking_origin *origin, xrt_device_type type)
{
	xrt_device *xdev = U_DEVICE_ALLOCATE(xrt_device, U_DEVICE_ALLOC_NO_FLAGS, 0, 0);
	xdev->name = XRT_DEVICE_SIMPLE_CONTROLLER;
	xdev->device_type = type;
	xdev->tracking_origin = origin;
	u_device_populate_function_pointers(xdev, dummy_device_get_tracked_pose, dummy_device_destroy);
	return xdev;
}

//! A builder that already populates left/right controllers and matching hand tracking.
xrt_result_t
open_with_existing_hands(xrt_builder *xb,
                         cJSON *config,
                         xrt_prober *xp,
                         xrt_tracking_origin *origin,
                         xrt_system_devices *xsysd,
                         xrt_frame_context *xfctx,
                         t_builder_options *tbo)
{
	xrt_device *l = make_dummy_hand(origin, XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER);
	xrt_device *r = make_dummy_hand(origin, XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER);
	xsysd->static_xdevs[xsysd->static_xdev_count++] = l;
	xsysd->static_xdevs[xsysd->static_xdev_count++] = r;
	tbo->left = l;
	tbo->right = r;
	tbo->hand_tracking.unobstructed.left = l;
	tbo->hand_tracking.conforming.right = r;
	return XRT_SUCCESS;
}

} // namespace


TEST_CASE("cv1touch_absent")
{
	std::string name = shm_name();
	setenv("CV1TOUCH_SHM_NAME", name.c_str(), 1);
	shm_unlink(name.c_str());

	CHECK_FALSE(cv1touch_is_running());

	xrt_device *xdevs[2] = {};
	CHECK(cv1touch_create_devices(xdevs) == 0);
	CHECK(xdevs[0] == nullptr);
}

TEST_CASE("cv1touch_devices")
{
	FakeDaemon daemon;
	CHECK(cv1touch_is_running());

	xrt_device *xdevs[2] = {};
	REQUIRE(cv1touch_create_devices(xdevs) == 2);
	xrt_device *left = xdevs[0];
	xrt_device *right = xdevs[1];

	CHECK(left->name == XRT_DEVICE_TOUCH_CONTROLLER_RIFT_CV1);
	CHECK(left->device_type == XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER);
	CHECK(right->device_type == XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER);
	CHECK(left->tracking_origin == right->tracking_origin);
	CHECK(left->tracking_origin->type == XRT_TRACKING_TYPE_CONSTELLATION);
	CHECK(left->tracking_origin->id.val != 0);
	CHECK(right->output_count == 1);
	CHECK(right->outputs[0].name == XRT_OUTPUT_NAME_TOUCH_HAPTIC);
	CHECK(find_input(left, XRT_INPUT_GENERIC_PALM_POSE) != nullptr);
	CHECK(find_input(right, XRT_INPUT_GENERIC_PALM_POSE) != nullptr);

	SECTION("grip, aim and palm pose offsets")
	{
		int64_t now = os_monotonic_get_ns();
		daemon.publish(CV1T_HAND_LEFT, make_identity_state(now));
		daemon.publish(CV1T_HAND_RIGHT, make_identity_state(now));

		xrt_space_relation lgrip = pose_of(left, XRT_INPUT_TOUCH_GRIP_POSE, now);
		xrt_space_relation rgrip = pose_of(right, XRT_INPUT_TOUCH_GRIP_POSE, now);
		xrt_space_relation laim = pose_of(left, XRT_INPUT_TOUCH_AIM_POSE, now);
		xrt_space_relation raim = pose_of(right, XRT_INPUT_TOUCH_AIM_POSE, now);
		xrt_space_relation rpalm = pose_of(right, XRT_INPUT_GENERIC_PALM_POSE, now);

		CHECK((uint32_t)lgrip.relation_flags == kAllTracked);
		CHECK((uint32_t)laim.relation_flags == kAllTracked);
		CHECK((uint32_t)rpalm.relation_flags == kAllTracked);

		// Grip sits in the handle (+Z back, -Y down); aim sits forward (-Z) near the trigger.
		CHECK(rgrip.pose.position.y < -0.02f);
		CHECK(rgrip.pose.position.z > 0.02f);
		CHECK(raim.pose.position.z < -0.04f);

		// Left and right offsets are mirrored across X.
		CHECK(lgrip.pose.position.x == Approx(-rgrip.pose.position.x).margin(1e-5));
		CHECK(lgrip.pose.position.y == Approx(rgrip.pose.position.y).margin(1e-5));
		CHECK(lgrip.pose.position.z == Approx(rgrip.pose.position.z).margin(1e-5));
		CHECK(laim.pose.position.x == Approx(-raim.pose.position.x).margin(1e-5));
		CHECK(laim.pose.position.z == Approx(raim.pose.position.z).margin(1e-5));

		// Grip and aim differ by about 60 degrees in pitch.
		float dot = fabsf(rgrip.pose.orientation.x * raim.pose.orientation.x +
		                  rgrip.pose.orientation.y * raim.pose.orientation.y +
		                  rgrip.pose.orientation.z * raim.pose.orientation.z +
		                  rgrip.pose.orientation.w * raim.pose.orientation.w);
		float angle_deg = 2.0f * acosf(CLAMP(dot, 0.0f, 1.0f)) * 180.0f / 3.14159265f;
		CHECK(angle_deg == Approx(60.0f).margin(0.5f));

		// Palm pose matches grip pose.
		CHECK(rpalm.pose.position.x == Approx(rgrip.pose.position.x).margin(1e-6));
		CHECK(rpalm.pose.position.y == Approx(rgrip.pose.position.y).margin(1e-6));
		CHECK(rpalm.pose.position.z == Approx(rgrip.pose.position.z).margin(1e-6));
	}

	SECTION("pose, velocities, lever arm and prediction")
	{
		int64_t now = os_monotonic_get_ns();
		cv1t_controller_state st = make_state(now);
		daemon.publish(CV1T_HAND_RIGHT, st);

		xrt_space_relation rel = pose(right, now);
		CHECK((uint32_t)rel.relation_flags == kAllTracked);
		// The body rate less its bias, +Y in the controller frame, is +Z in the world.
		CHECK(rel.angular_velocity.x == Approx(0.0f).margin(1e-5));
		CHECK(rel.angular_velocity.y == Approx(0.0f).margin(1e-5));
		CHECK(rel.angular_velocity.z == Approx(0.75f).margin(1e-5));

		// Tangential velocity adds omega x (R * grip_offset) to the body's linear velocity.
		// R is +90 deg about +X: (x, y, z) -> (x, -z, y). With omega = (0, 0, 0.75):
		// omega x r = (-0.75 * r_y, 0.75 * r_x, 0) = (0.75 * offset_z, 0.75 * offset_x, 0).
		CHECK(rel.linear_velocity.x == Approx(0.5f + 0.75f * 0.037104f).margin(1e-4));
		CHECK(rel.linear_velocity.y == Approx(0.75f * -0.000240f).margin(1e-4));
		CHECK(rel.linear_velocity.z == Approx(0.0f).margin(1e-5));

		xrt_space_relation ignored = XRT_SPACE_RELATION_ZERO;
		CHECK(xrt_device_get_tracked_pose(right, XRT_INPUT_GENERIC_HEAD_POSE, now, &ignored) ==
		      XRT_ERROR_INPUT_UNSUPPORTED);

		// Predicted along the velocity, capped at 100 ms.
		xrt_space_relation p0 = pose(right, now);
		xrt_space_relation p20 = pose(right, now + 20 * U_TIME_1MS_IN_NS);
		xrt_space_relation p100 = pose(right, now + 100 * U_TIME_1MS_IN_NS);
		xrt_space_relation p1000 = pose(right, now + U_TIME_1S_IN_NS);
		CHECK(p20.pose.position.x > p0.pose.position.x);
		CHECK(p1000.pose.position.x == Approx(p100.pose.position.x).margin(1e-5));
		CHECK(p1000.pose.position.y == Approx(p100.pose.position.y).margin(1e-5));
		CHECK(p1000.pose.position.z == Approx(p100.pose.position.z).margin(1e-5));
	}

	SECTION("pose without a recent position fix does not extrapolate")
	{
		int64_t now = os_monotonic_get_ns();
		cv1t_controller_state st = make_state(now);
		st.ang_vel[1] = 0.0f;
		st.gyro_bias[1] = 0.0f;
		st.last_position_fix_host_ns = (uint64_t)(now - 300 * U_TIME_1MS_IN_NS);
		daemon.publish(CV1T_HAND_RIGHT, st);

		// Even with CV1T_FLAG_POSITION still set, an expired optical fix drops linear velocity and tracked bit.
		xrt_space_relation rel0 = pose(right, now);
		xrt_space_relation rel20 = pose(right, now + 20 * U_TIME_1MS_IN_NS);
		uint32_t expected = kHeld | (uint32_t)XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
		                    (uint32_t)XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT;
		CHECK((uint32_t)rel20.relation_flags == expected);
		CHECK(rel20.pose.position.x == Approx(rel0.pose.position.x).margin(1e-6));
	}

	SECTION("bad quaternion or position is rejected cleanly")
	{
		int64_t now = os_monotonic_get_ns();
		cv1t_controller_state st = make_identity_state(now);
		st.orient[3] = 0.0f; // zero quaternion
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK(pose(right, now).relation_flags == 0);

		st = make_identity_state(now);
		st.orient[0] = std::numeric_limits<float>::quiet_NaN();
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK(pose(right, now).relation_flags == 0);

		st = make_identity_state(now);
		st.pos[1] = std::numeric_limits<float>::infinity();
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK(pose(right, now).relation_flags == 0);
	}

	SECTION("stale, radio gap and gone")
	{
		int64_t now = os_monotonic_get_ns();
		cv1t_controller_state st_stale = make_state(now - 200 * U_TIME_1MS_IN_NS);
		daemon.publish(CV1T_HAND_RIGHT, st_stale);
		xrt_space_relation rel = pose(right, now);
		CHECK((uint32_t)rel.relation_flags == kHeld);

		cv1t_controller_state st = make_state(now - 3 * U_TIME_1S_IN_NS);
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK(pose(right, now).relation_flags == 0);

		st.flags |= CV1T_FLAG_RADIO_GAP;
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK((uint32_t)pose(right, now).relation_flags == kHeld);

		st.sample_host_ns = (uint64_t)(now - 12 * U_TIME_1S_IN_NS);
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK(pose(right, now).relation_flags == 0);

		st = make_state(now);
		st.flags = 0;
		daemon.publish(CV1T_HAND_RIGHT, st);
		CHECK(pose(right, now).relation_flags == 0);
	}

	SECTION("inputs right and active transitions")
	{
		// Before any hand state is published, all inputs are inactive.
		CHECK_FALSE(find_input(right, XRT_INPUT_TOUCH_A_CLICK)->active);
		CHECK_FALSE(find_input(right, XRT_INPUT_TOUCH_GRIP_POSE)->active);

		cv1t_controller_state st = make_state(os_monotonic_get_ns());
		st.buttons = CV1T_BTN_A | CV1T_BTN_SYSTEM | CV1T_BTN_STICK;
		st.touches = CV1T_TOUCH_A | CV1T_TOUCH_TRIGGER | CV1T_TOUCH_THUMBREST;
		daemon.publish(CV1T_HAND_RIGHT, st);
		REQUIRE(xrt_device_update_inputs(right) == XRT_SUCCESS);

		CHECK(find_input(right, XRT_INPUT_TOUCH_A_CLICK)->active);
		CHECK(find_input(right, XRT_INPUT_TOUCH_GRIP_POSE)->active);
		CHECK(find_input(right, XRT_INPUT_GENERIC_PALM_POSE)->active);
		CHECK(pressed(right, XRT_INPUT_TOUCH_A_CLICK));
		CHECK(pressed(right, XRT_INPUT_TOUCH_A_TOUCH));
		CHECK_FALSE(pressed(right, XRT_INPUT_TOUCH_B_CLICK));
		CHECK_FALSE(pressed(right, XRT_INPUT_TOUCH_B_TOUCH));
		CHECK(pressed(right, XRT_INPUT_TOUCH_SYSTEM_CLICK));
		CHECK(pressed(right, XRT_INPUT_TOUCH_THUMBSTICK_CLICK));
		CHECK(pressed(right, XRT_INPUT_TOUCH_THUMBSTICK_TOUCH)); // pressing it touches it
		CHECK(pressed(right, XRT_INPUT_TOUCH_TRIGGER_TOUCH));
		CHECK(pressed(right, XRT_INPUT_TOUCH_TRIGGER_PROXIMITY));
		CHECK(pressed(right, XRT_INPUT_TOUCH_THUMBREST_TOUCH));
		CHECK(pressed(right, XRT_INPUT_TOUCH_THUMB_PROXIMITY));
		CHECK(find_input(right, XRT_INPUT_TOUCH_TRIGGER_VALUE)->value.vec1.x == Approx(0.75f));
		CHECK(find_input(right, XRT_INPUT_TOUCH_SQUEEZE_VALUE)->value.vec1.x == Approx(0.5f));
		CHECK(find_input(right, XRT_INPUT_TOUCH_THUMBSTICK)->value.vec2.x == Approx(-0.25f));
		CHECK(find_input(right, XRT_INPUT_TOUCH_THUMBSTICK)->value.vec2.y == Approx(0.5f));
		CHECK(find_input(right, XRT_INPUT_TOUCH_A_CLICK)->timestamp == (int64_t)st.sample_host_ns);

		bool present = false;
		bool charging = true;
		float charge = 0.0f;
		REQUIRE(xrt_device_get_battery_status(right, &present, &charging, &charge) == XRT_SUCCESS);
		CHECK(present);
		CHECK_FALSE(charging);
		CHECK(charge == Approx(0.8f));

		// A disconnected controller deactivates and releases everything.
		st.flags = 0;
		daemon.publish(CV1T_HAND_RIGHT, st);
		REQUIRE(xrt_device_update_inputs(right) == XRT_SUCCESS);
		CHECK_FALSE(find_input(right, XRT_INPUT_TOUCH_A_CLICK)->active);
		CHECK_FALSE(find_input(right, XRT_INPUT_TOUCH_GRIP_POSE)->active);
		CHECK_FALSE(pressed(right, XRT_INPUT_TOUCH_A_CLICK));
		CHECK_FALSE(pressed(right, XRT_INPUT_TOUCH_THUMB_PROXIMITY));
		CHECK(find_input(right, XRT_INPUT_TOUCH_TRIGGER_VALUE)->value.vec1.x == 0.0f);
		REQUIRE(xrt_device_get_battery_status(right, &present, &charging, &charge) == XRT_SUCCESS);
		CHECK_FALSE(present);
	}

	SECTION("inputs left")
	{
		cv1t_controller_state st = make_state(os_monotonic_get_ns());
		st.buttons = CV1T_BTN_Y | CV1T_BTN_SYSTEM;
		st.touches = CV1T_TOUCH_X | CV1T_TOUCH_STICK;
		daemon.publish(CV1T_HAND_LEFT, st);
		REQUIRE(xrt_device_update_inputs(left) == XRT_SUCCESS);

		CHECK(find_input(left, XRT_INPUT_TOUCH_X_CLICK)->active);
		CHECK_FALSE(pressed(left, XRT_INPUT_TOUCH_X_CLICK));
		CHECK(pressed(left, XRT_INPUT_TOUCH_X_TOUCH));
		CHECK(pressed(left, XRT_INPUT_TOUCH_Y_CLICK));
		CHECK_FALSE(pressed(left, XRT_INPUT_TOUCH_Y_TOUCH));
		CHECK(pressed(left, XRT_INPUT_TOUCH_MENU_CLICK));
		CHECK_FALSE(pressed(left, XRT_INPUT_TOUCH_THUMBSTICK_CLICK));
		CHECK(pressed(left, XRT_INPUT_TOUCH_THUMBSTICK_TOUCH));
		CHECK_FALSE(pressed(left, XRT_INPUT_TOUCH_TRIGGER_PROXIMITY));
		CHECK(pressed(left, XRT_INPUT_TOUCH_THUMB_PROXIMITY));
	}

	SECTION("haptics")
	{
		xrt_output_value value = {};
		value.type = XRT_OUTPUT_VALUE_TYPE_VIBRATION;
		value.vibration.duration_ns = 250 * U_TIME_1MS_IN_NS;
		value.vibration.frequency = 160.0f;
		value.vibration.amplitude = 1.0f;
		xrt_device_set_output(right, XRT_OUTPUT_NAME_TOUCH_HAPTIC, &value);
		REQUIRE(daemon.wait_lines(1).size() == 1);

		value.vibration.duration_ns = XRT_MIN_HAPTIC_DURATION;
		value.vibration.frequency = XRT_FREQUENCY_UNSPECIFIED;
		value.vibration.amplitude = 0.5f;
		xrt_device_set_output(left, XRT_OUTPUT_NAME_TOUCH_HAPTIC, &value);
		REQUIRE(daemon.wait_lines(2).size() == 2);

		// Stop vibration sends amplitude 0.
		value.vibration.duration_ns = 0;
		value.vibration.frequency = 0.0f;
		value.vibration.amplitude = 0.0f;
		xrt_device_set_output(right, XRT_OUTPUT_NAME_TOUCH_HAPTIC, &value);

		std::vector<std::string> lines = daemon.wait_lines(3);
		REQUIRE(lines.size() == 3);
		CHECK(lines[0] == "haptic right 0.2500 160.0 1.000");
		CHECK(lines[1] == "haptic left 0.0100 320.0 0.500");
		CHECK(lines[2] == "haptic right 0.0100 320.0 0.000");
	}

	SECTION("daemon exit and restart")
	{
		int64_t now = os_monotonic_get_ns();
		daemon.publish(CV1T_HAND_RIGHT, make_state(now));
		CHECK((uint32_t)pose(right, now).relation_flags == kAllTracked);

		__atomic_store_n(&daemon.shm->magic, 0u, __ATOMIC_RELEASE);
		CHECK_FALSE(cv1touch_is_running());
		CHECK(pose(right, now).relation_flags == 0);
		REQUIRE(xrt_device_update_inputs(right) == XRT_SUCCESS);
		CHECK_FALSE(find_input(right, XRT_INPUT_TOUCH_A_CLICK)->active);

		__atomic_store_n(&daemon.shm->magic, CV1T_SHM_MAGIC, __ATOMIC_RELEASE);
		CHECK(cv1touch_is_running());
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		now = os_monotonic_get_ns();
		daemon.publish(CV1T_HAND_RIGHT, make_state(now));
		CHECK((uint32_t)pose(right, now).relation_flags == kAllTracked);
		REQUIRE(xrt_device_update_inputs(right) == XRT_SUCCESS);
		CHECK(find_input(right, XRT_INPUT_TOUCH_A_CLICK)->active);
	}

	xrt_device_destroy(&left);
	xrt_device_destroy(&right);
}

TEST_CASE("cv1touch_builder_roles")
{
	FakeDaemon daemon;

	SECTION("empty builder gets cv1touch controllers")
	{
		xrt_system_devices *xsysd = nullptr;
		xrt_space_overseer *xso = nullptr;
		REQUIRE(t_builder_roles_helper_open_system(nullptr, nullptr, nullptr, nullptr, &xsysd, &xso,
		                                           open_nothing) == XRT_SUCCESS);

		REQUIRE(xsysd->static_xdev_count == 2);
		xrt_system_roles roles = XRT_SYSTEM_ROLES_INIT;
		REQUIRE(xrt_system_devices_get_roles(xsysd, &roles) == XRT_SUCCESS);
		REQUIRE(roles.left >= 0);
		REQUIRE(roles.right >= 0);
		CHECK(xsysd->static_xdevs[roles.left]->device_type == XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER);
		CHECK(xsysd->static_xdevs[roles.right]->device_type == XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER);
		CHECK(xsysd->static_xdevs[roles.left]->name == XRT_DEVICE_TOUCH_CONTROLLER_RIFT_CV1);

		xrt_space_overseer_destroy(&xso);
		xrt_system_devices_destroy(&xsysd);
	}

	SECTION("replaces existing hand roles and clears displaced hand tracking")
	{
		xrt_system_devices *xsysd = nullptr;
		xrt_space_overseer *xso = nullptr;
		REQUIRE(t_builder_roles_helper_open_system(nullptr, nullptr, nullptr, nullptr, &xsysd, &xso,
		                                           open_with_existing_hands) == XRT_SUCCESS);

		REQUIRE(xsysd->static_xdev_count == 4);
		xrt_system_roles roles = XRT_SYSTEM_ROLES_INIT;
		REQUIRE(xrt_system_devices_get_roles(xsysd, &roles) == XRT_SUCCESS);
		REQUIRE(roles.left >= 0);
		REQUIRE(roles.right >= 0);
		CHECK(xsysd->static_xdevs[roles.left]->name == XRT_DEVICE_TOUCH_CONTROLLER_RIFT_CV1);
		CHECK(xsysd->static_xdevs[roles.right]->name == XRT_DEVICE_TOUCH_CONTROLLER_RIFT_CV1);
		CHECK(xsysd->static_roles.hand_tracking.unobstructed.left == nullptr);
		CHECK(xsysd->static_roles.hand_tracking.conforming.right == nullptr);

		xrt_space_overseer_destroy(&xso);
		xrt_system_devices_destroy(&xsysd);
	}
}

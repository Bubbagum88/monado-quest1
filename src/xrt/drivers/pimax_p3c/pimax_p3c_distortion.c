// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pimax P3C panels and lens distortion.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_time.h"

#include "pimax_p3c_distortion.h"


#define TABLE_STEP 20.0f
#define TABLE_SIZE 118

struct lens_channel
{
	float center_x, center_y;

	//! Tangent of the angle off the lens axis, every TABLE_STEP pixels from the center.
	float tan_angle[TABLE_SIZE];
};

struct lens_eye
{
	float tan_left, tan_right, tan_up, tan_down;

	struct lens_channel channels[3];
};

struct pimax_p3c_lens
{
	//! Outward tilt of each lens axis.
	float cant_deg;

	//! Degrees.
	float fov_extend_temple, fov_extend_nose, fov_extend_up, fov_extend_down;

	const struct lens_eye *eyes;
};

/*!
 * Measured on one Dream Air with a calibrated camera on each lens axis, per colour channel: the panel's pixel to ray
 * direction, fitted as a lens centre and a radial table. The tilt is the angle between the two measured lens axes,
 * halved. The field of view is the rectangle that stays on the panel through the lens centre, widened 2° towards the
 * temple and 3° up and down so the image reaches the panel's corners.
 */
// clang-format off
static const struct lens_eye dream_air_eyes[2] = {
	{
		1.188212f, 1.025153f, 0.905487f, 0.965809f,
		{
			{
				1979.608f, 1745.548f,
				{
					0.000000f, 0.007635f, 0.015285f, 0.022949f, 0.030625f, 0.038312f, 0.046011f, 0.053719f,
					0.061437f, 0.069165f, 0.076903f, 0.084651f, 0.092412f, 0.100185f, 0.107971f, 0.115774f,
					0.123593f, 0.131432f, 0.139293f, 0.147177f, 0.155088f, 0.163025f, 0.170991f, 0.178988f,
					0.187018f, 0.195081f, 0.203181f, 0.211318f, 0.219495f, 0.227714f, 0.235977f, 0.244285f,
					0.252640f, 0.261046f, 0.269503f, 0.278014f, 0.286580f, 0.295205f, 0.303892f, 0.312642f,
					0.321459f, 0.330346f, 0.339305f, 0.348340f, 0.357454f, 0.366649f, 0.375930f, 0.385300f,
					0.394762f, 0.404320f, 0.413976f, 0.423736f, 0.433604f, 0.443583f, 0.453680f, 0.463900f,
					0.474247f, 0.484727f, 0.495346f, 0.506109f, 0.517021f, 0.528090f, 0.539321f, 0.550720f,
					0.562295f, 0.574055f, 0.586008f, 0.598165f, 0.610534f, 0.623126f, 0.635951f, 0.649020f,
					0.662343f, 0.675931f, 0.689795f, 0.703944f, 0.718389f, 0.733140f, 0.748207f, 0.763600f,
					0.779330f, 0.795409f, 0.811854f, 0.828682f, 0.845912f, 0.863563f, 0.881655f, 0.900207f,
					0.919241f, 0.938819f, 0.959043f, 0.980019f, 1.001861f, 1.024684f, 1.048608f, 1.073757f,
					1.100253f, 1.128197f, 1.157687f, 1.188822f, 1.221706f, 1.256443f, 1.293142f, 1.331883f,
					1.372072f, 1.412547f, 1.452357f, 1.487425f, 1.514446f, 1.537604f, 1.565302f, 1.590456f,
					1.615611f, 1.640766f, 1.665920f, 1.691075f, 1.716979f, 1.745621f,
				},
			},
			{
				1979.361f, 1745.930f,
				{
					0.000000f, 0.007657f, 0.015329f, 0.023016f, 0.030716f, 0.038428f, 0.046151f, 0.053884f,
					0.061627f, 0.069381f, 0.077144f, 0.084918f, 0.092704f, 0.100502f, 0.108315f, 0.116142f,
					0.123987f, 0.131852f, 0.139738f, 0.147648f, 0.155584f, 0.163547f, 0.171540f, 0.179563f,
					0.187619f, 0.195709f, 0.203836f, 0.212001f, 0.220206f, 0.228453f, 0.236744f, 0.245081f,
					0.253466f, 0.261901f, 0.270389f, 0.278931f, 0.287529f, 0.296187f, 0.304907f, 0.313691f,
					0.322543f, 0.331465f, 0.340461f, 0.349534f, 0.358686f, 0.367922f, 0.377244f, 0.386656f,
					0.396161f, 0.405763f, 0.415466f, 0.425273f, 0.435189f, 0.445219f, 0.455369f, 0.465642f,
					0.476045f, 0.486583f, 0.497262f, 0.508087f, 0.519065f, 0.530201f, 0.541502f, 0.552974f,
					0.564624f, 0.576463f, 0.588500f, 0.600743f, 0.613205f, 0.625894f, 0.638821f, 0.651999f,
					0.665437f, 0.679148f, 0.693142f, 0.707429f, 0.722020f, 0.736925f, 0.752153f, 0.767717f,
					0.783627f, 0.799895f, 0.816539f, 0.833579f, 0.851037f, 0.868933f, 0.887290f, 0.906129f,
					0.925475f, 0.945394f, 0.965994f, 0.987390f, 1.009702f, 1.033051f, 1.057566f, 1.083380f,
					1.110622f, 1.139412f, 1.169864f, 1.202097f, 1.236233f, 1.272398f, 1.310721f, 1.351294f,
					1.393288f, 1.434356f, 1.472912f, 1.505419f, 1.533690f, 1.560916f, 1.589494f, 1.615036f,
					1.640579f, 1.666122f, 1.691664f, 1.717207f, 1.743511f, 1.772595f,
				},
			},
			{
				1978.758f, 1745.241f,
				{
					0.000000f, 0.007689f, 0.015392f, 0.023109f, 0.030838f, 0.038579f, 0.046330f, 0.054091f,
					0.061862f, 0.069643f, 0.077435f, 0.085237f, 0.093052f, 0.100879f, 0.108720f, 0.116578f,
					0.124453f, 0.132348f, 0.140266f, 0.148208f, 0.156176f, 0.164172f, 0.172198f, 0.180255f,
					0.188346f, 0.196471f, 0.204633f, 0.212834f, 0.221076f, 0.229361f, 0.237690f, 0.246066f,
					0.254490f, 0.262965f, 0.271493f, 0.280076f, 0.288716f, 0.297416f, 0.306178f, 0.315006f,
					0.323902f, 0.332869f, 0.341911f, 0.351031f, 0.360231f, 0.369516f, 0.378888f, 0.388352f,
					0.397910f, 0.407567f, 0.417326f, 0.427191f, 0.437167f, 0.447260f, 0.457473f, 0.467814f,
					0.478286f, 0.488897f, 0.499651f, 0.510555f, 0.521615f, 0.532837f, 0.544228f, 0.555794f,
					0.567543f, 0.579486f, 0.591632f, 0.603991f, 0.616574f, 0.629391f, 0.642454f, 0.655775f,
					0.669365f, 0.683237f, 0.697401f, 0.711868f, 0.726650f, 0.741757f, 0.757200f, 0.772991f,
					0.789142f, 0.805665f, 0.822582f, 0.839916f, 0.857691f, 0.875931f, 0.894662f, 0.913909f,
					0.933702f, 0.954112f, 0.975254f, 0.997252f, 1.020233f, 1.044329f, 1.069677f, 1.096418f,
					1.124702f, 1.154692f, 1.186561f, 1.220489f, 1.256658f, 1.295257f, 1.336480f, 1.380433f,
					1.425294f, 1.468932f, 1.509109f, 1.541178f, 1.567207f, 1.594930f, 1.624132f, 1.650234f,
					1.676336f, 1.702438f, 1.728539f, 1.754641f, 1.781520f, 1.811240f,
				},
			},
		},
	},
	{
		1.030292f, 1.183651f, 0.895093f, 0.977304f,
		{
			{
				1864.256f, 1734.737f,
				{
					0.000000f, 0.007692f, 0.015373f, 0.023047f, 0.030717f, 0.038387f, 0.046060f, 0.053738f,
					0.061425f, 0.069123f, 0.076834f, 0.084561f, 0.092304f, 0.100067f, 0.107849f, 0.115652f,
					0.123478f, 0.131326f, 0.139197f, 0.147092f, 0.155012f, 0.162959f, 0.170935f, 0.178940f,
					0.186978f, 0.195049f, 0.203155f, 0.211298f, 0.219480f, 0.227704f, 0.235969f, 0.244280f,
					0.252638f, 0.261045f, 0.269503f, 0.278015f, 0.286582f, 0.295208f, 0.303895f, 0.312645f,
					0.321461f, 0.330346f, 0.339303f, 0.348334f, 0.357443f, 0.366632f, 0.375905f, 0.385264f,
					0.394714f, 0.404256f, 0.413895f, 0.423634f, 0.433479f, 0.443433f, 0.453503f, 0.463695f,
					0.474014f, 0.484466f, 0.495057f, 0.505795f, 0.516685f, 0.527734f, 0.538949f, 0.550338f,
					0.561908f, 0.573667f, 0.585624f, 0.597788f, 0.610168f, 0.622772f, 0.635611f, 0.648694f,
					0.662030f, 0.675631f, 0.689506f, 0.703664f, 0.718115f, 0.732869f, 0.747937f, 0.763328f,
					0.779052f, 0.795123f, 0.811559f, 0.828381f, 0.845612f, 0.863274f, 0.881391f, 0.899986f,
					0.919086f, 0.938753f, 0.959087f, 0.980193f, 1.002181f, 1.025165f, 1.049262f, 1.074592f,
					1.101275f, 1.129398f, 1.159045f, 1.190302f, 1.223256f, 1.257995f, 1.294612f, 1.333121f,
					1.371815f, 1.410043f, 1.445383f, 1.472498f, 1.497828f, 1.530427f, 1.564898f, 1.599369f,
					1.633840f, 1.668311f, 1.702782f, 1.737253f, 1.771724f, 1.806195f,
				},
			},
			{
				1864.229f, 1735.453f,
				{
					0.000000f, 0.007714f, 0.015419f, 0.023117f, 0.030812f, 0.038507f, 0.046205f, 0.053910f,
					0.061622f, 0.069346f, 0.077083f, 0.084834f, 0.092603f, 0.100390f, 0.108196f, 0.116024f,
					0.123874f, 0.131746f, 0.139641f, 0.147561f, 0.155506f, 0.163479f, 0.171480f, 0.179512f,
					0.187576f, 0.195674f, 0.203808f, 0.211979f, 0.220190f, 0.228442f, 0.236738f, 0.245079f,
					0.253468f, 0.261906f, 0.270396f, 0.278939f, 0.287540f, 0.296198f, 0.304919f, 0.313703f,
					0.322554f, 0.331475f, 0.340468f, 0.349536f, 0.358683f, 0.367911f, 0.377224f, 0.386625f,
					0.396116f, 0.405702f, 0.415386f, 0.425171f, 0.435063f, 0.445067f, 0.455188f, 0.465433f,
					0.475807f, 0.486316f, 0.496968f, 0.507767f, 0.518722f, 0.529839f, 0.541125f, 0.552587f,
					0.564234f, 0.576075f, 0.588117f, 0.600371f, 0.612846f, 0.625550f, 0.638495f, 0.651690f,
					0.665146f, 0.678873f, 0.692882f, 0.707182f, 0.721783f, 0.736696f, 0.751931f, 0.767499f,
					0.783409f, 0.799676f, 0.816320f, 0.833365f, 0.850835f, 0.868754f, 0.887150f, 0.906048f,
					0.925478f, 0.945506f, 0.966240f, 0.987792f, 1.010279f, 1.033822f, 1.058547f, 1.084584f,
					1.112061f, 1.141087f, 1.171772f, 1.204223f, 1.238556f, 1.274885f, 1.313330f, 1.353892f,
					1.394301f, 1.432508f, 1.464628f, 1.490674f, 1.520231f, 1.555071f, 1.590097f, 1.625123f,
					1.660149f, 1.695176f, 1.730202f, 1.765228f, 1.800254f, 1.835280f,
				},
			},
			{
				1863.969f, 1735.110f,
				{
					0.000000f, 0.007748f, 0.015485f, 0.023215f, 0.030941f, 0.038667f, 0.046395f, 0.054129f,
					0.061871f, 0.069624f, 0.077390f, 0.085171f, 0.092970f, 0.100786f, 0.108623f, 0.116481f,
					0.124361f, 0.132265f, 0.140192f, 0.148144f, 0.156122f, 0.164127f, 0.172162f, 0.180228f,
					0.188327f, 0.196461f, 0.204631f, 0.212839f, 0.221087f, 0.229377f, 0.237711f, 0.246091f,
					0.254519f, 0.262997f, 0.271528f, 0.280113f, 0.288755f, 0.297457f, 0.306220f, 0.315048f,
					0.323944f, 0.332910f, 0.341949f, 0.351065f, 0.360260f, 0.369538f, 0.378902f, 0.388355f,
					0.397900f, 0.407542f, 0.417283f, 0.427128f, 0.437081f, 0.447148f, 0.457336f, 0.467649f,
					0.478094f, 0.488678f, 0.499406f, 0.510287f, 0.521326f, 0.532531f, 0.543909f, 0.555468f,
					0.567216f, 0.579163f, 0.591317f, 0.603688f, 0.616285f, 0.629120f, 0.642202f, 0.655541f,
					0.669150f, 0.683038f, 0.697217f, 0.711698f, 0.726491f, 0.741609f, 0.757061f, 0.772861f,
					0.789019f, 0.805550f, 0.822477f, 0.839827f, 0.857625f, 0.875899f, 0.894678f, 0.913991f,
					0.933871f, 0.954391f, 0.975671f, 0.997837f, 1.021020f, 1.045355f, 1.070983f, 1.098049f,
					1.126700f, 1.157079f, 1.189331f, 1.223603f, 1.260050f, 1.298828f, 1.340098f, 1.383794f,
					1.427358f, 1.468250f, 1.501505f, 1.524679f, 1.552842f, 1.588428f, 1.624205f, 1.659982f,
					1.695759f, 1.731536f, 1.767313f, 1.803090f, 1.838867f, 1.874643f,
				},
			},
		},
	},
};
// clang-format on

static const struct pimax_p3c_lens dream_air_lens = {
    .cant_deg = 1.25f,
    .fov_extend_temple = 2.0f,
    .fov_extend_nose = 0.0f,
    .fov_extend_up = 3.0f,
    .fov_extend_down = 3.0f,
    .eyes = dream_air_eyes,
};

const struct pimax_p3c_optics pimax_p3c_optics_dream_air = {
    .w_pixels = 3840,
    .h_pixels = 3552,
    .refresh_hz = 90,
    .lines_total = 3888,
    // Measured with a camera through the lenses.
    .first_pixel_out_to_photons_ns = 5100 * U_TIME_1US_IN_NS,
    .lens = &dream_air_lens,
};

static float
widen(float tan_angle, float extra_deg)
{
	return tanf(atanf(tan_angle) + (float)DEG_TO_RAD(extra_deg));
}

static float
sample_table(const float *table, float radius_px)
{
	float position = radius_px / TABLE_STEP;
	int index = (int)position;

	// Extrapolate past the end.
	if (index > TABLE_SIZE - 2) {
		index = TABLE_SIZE - 2;
	}

	float fraction = position - (float)index;

	return (float)math_lerp(table[index], table[index + 1], fraction);
}

//! Tangents, positive.
static void
get_widened_fov(
    const struct pimax_p3c_lens *lens, uint32_t view, float *out_left, float *out_right, float *out_up, float *out_down)
{
	const struct lens_eye *eye = &lens->eyes[view == 0 ? 0 : 1];
	bool left = view == 0;

	*out_left = widen(eye->tan_left, left ? lens->fov_extend_temple : lens->fov_extend_nose);
	*out_right = widen(eye->tan_right, left ? lens->fov_extend_nose : lens->fov_extend_temple);
	*out_up = widen(eye->tan_up, lens->fov_extend_up);
	*out_down = widen(eye->tan_down, lens->fov_extend_down);
}

void
pimax_p3c_distortion_get_fov(const struct pimax_p3c_optics *optics, uint32_t view, struct xrt_fov *out_fov)
{
	float left, right, up, down;
	get_widened_fov(optics->lens, view, &left, &right, &up, &down);

	out_fov->angle_left = -atanf(left);
	out_fov->angle_right = atanf(right);
	out_fov->angle_up = atanf(up);
	out_fov->angle_down = -atanf(down);
}

void
pimax_p3c_distortion_get_view_orientation(const struct pimax_p3c_optics *optics,
                                          uint32_t view,
                                          struct xrt_quat *out_orientation)
{
	const struct xrt_vec3 up = {0.0f, 1.0f, 0.0f};
	float angle = (float)DEG_TO_RAD(optics->lens->cant_deg);

	math_quat_from_angle_vector(view == 0 ? angle : -angle, &up, out_orientation);
}

void
pimax_p3c_distortion_compute(
    const struct pimax_p3c_optics *optics, uint32_t view, float u, float v, struct xrt_uv_triplet *out_result)
{
	const struct lens_eye *eye = &optics->lens->eyes[view == 0 ? 0 : 1];
	struct xrt_vec2 *outs[3] = {&out_result->r, &out_result->g, &out_result->b};

	float left, right, up, down;
	get_widened_fov(optics->lens, view, &left, &right, &up, &down);

	for (int c = 0; c < 3; c++) {
		const struct lens_channel *channel = &eye->channels[c];

		float x = u * (float)optics->w_pixels - channel->center_x;
		float y = v * (float)optics->h_pixels - channel->center_y;
		float radius = sqrtf(x * x + y * y);

		float scale = radius > 0.0f ? sample_table(channel->tan_angle, radius) / radius : 0.0f;

		outs[c]->x = (x * scale + left) / (left + right);
		outs[c]->y = (y * scale + up) / (up + down);
	}
}

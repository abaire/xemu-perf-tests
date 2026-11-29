#include "test_suite.h"

#include <algorithm>
#include <sstream>

#include "debug_output.h"
#include "nxdk_ext.h"
#include "pushbuffer.h"
#include "test_host.h"
#include "texture_format.h"
#include "xbox_math_matrix.h"
#include "xbox_math_types.h"

using namespace PBKitPlusPlus;
using namespace XboxMath;

#define SET_MASK(mask, val) (((val) << (__builtin_ffs(mask) - 1)) & (mask))

TestSuite::TestSuite(TestHost& host, std::string output_dir, std::string suite_name, const Config& config)
    : host_(host), output_dir_(std::move(output_dir)), suite_name_(std::move(suite_name)) {
  output_dir_ += "\\";
  output_dir_ += suite_name_;
  std::replace(output_dir_.begin(), output_dir_.end(), ' ', '_');
}

std::vector<std::string> TestSuite::TestNames() const {
  std::vector<std::string> ret;
  ret.reserve(tests_.size());

  for (auto& kv : tests_) {
    ret.push_back(kv.first);
  }
  return std::move(ret);
}

void TestSuite::DisableTests(const std::set<std::string>& tests_to_skip) {
  for (auto& name : tests_to_skip) {
    tests_.erase(name);
  }
}

void TestSuite::Run(const std::string& test_name, uint32_t frame_count) {
  auto it = tests_.find(test_name);
  if (it == tests_.end()) {
    ASSERT(!"Invalid test name");
  }

  if (!frame_count) {
    host_.PreTest();
  }

  SetupTest();
  it->second();
  TearDownTest();
}

void TestSuite::RunAll() {
  auto names = TestNames();
  for (const auto& test_name : names) {
    Run(test_name, true);
  }
}

TestHost::SustainedSummary TestSuite::RunSustained(const std::string& test_name, uint32_t warmup_frames,
                                                   uint32_t measure_frames, bool log, uint32_t abort_busy_us) {
  auto it = tests_.find(test_name);
  if (it == tests_.end()) {
    ASSERT(!"Invalid test name");
  }

  PrintMsg("Starting sustained %s::%s\n", suite_name_.c_str(), test_name.c_str());

  // Sustained mode uses the same workload as interactive continuous mode.
  const bool previous_save_results = host_.GetSaveResults();
  host_.SetSaveResults(false);
  host_.PreTest();
  host_.BeginSustainedCapture(measure_frames);

  const uint32_t total_frames = warmup_frames + measure_frames;
  bool aborted = false;
  uint32_t frames_over_abort = 0;
  for (uint32_t frame = 0; frame < total_frames; ++frame) {
    host_.SetSustainedRecording(frame >= warmup_frames);
    host_.BeginSustainedFrame();
    SetupTest();
    it->second();
    TearDownTest();

    // The first frame is excluded because it includes one-time setup costs such as shader compilation. Two frames in a
    // row must exceed the threshold so that a single one-off stall does not abort a load that would otherwise pass.
    if (abort_busy_us && frame) {
      frames_over_abort = host_.GetLastSustainedFrameBusyUs() > abort_busy_us ? frames_over_abort + 1 : 0;
      if (frames_over_abort >= 2) {
        aborted = true;
        break;
      }
    }
  }

  uint32_t load = 0;
  auto load_it = effective_loads_.find(test_name);
  if (load_it != effective_loads_.end()) {
    load = load_it->second;
  }
  auto summary = host_.EndSustainedCapture(suite_name_, test_name, load, aborted);
  if (log) {
    host_.LogSustainedCapture(suite_name_, test_name, load, warmup_frames);
  }
  host_.SetSaveResults(previous_save_results);
  return summary;
}

TestSuite::CalibrationResult TestSuite::Calibrate(const std::string& test_name, const CalibrationSettings& settings) {
  // Number of times the load may be doubled while searching for a failing load.
  static constexpr uint32_t kMaxDoublings = 24;
  // Number of times the confirmation run may step the load down before giving up.
  static constexpr uint32_t kMaxConfirmAttempts = 3;

  // A run stops once two frames in a row take this long, since it cannot pass. This keeps loads far over budget, which
  // the search probes when doubling, from taking a very long time.
  static constexpr uint32_t kAbortBudgetMultiple = 4;

  CalibrationResult result{};

  if (uncalibrated_tests_.count(test_name)) {
    result.status = "excluded";
    return result;
  }

  const uint32_t abort_busy_us = settings.target_busy_p95_us * kAbortBudgetMultiple;
  auto passes = [&settings](const TestHost::SustainedSummary& summary) {
    return summary.frames && !summary.aborted && summary.busy_p95_us <= settings.target_busy_p95_us &&
           !summary.missed_vblanks && !summary.fence_timeouts;
  };
  // A run that failed only because of missed vblanks, while its frames were otherwise within the target, may have been
  // hit by a one-off stall rather than by the load itself. Aborted runs are not retried: a single stall cannot abort a
  // run, and an aborted run that stopped during warmup has no recorded frames to judge it by.
  auto failed_sporadically = [&settings](const TestHost::SustainedSummary& summary) {
    return summary.frames && !summary.aborted && !summary.fence_timeouts &&
           summary.busy_p95_us <= settings.target_busy_p95_us && summary.missed_vblanks;
  };

  // Runs the test at `load` (or at its default load if `use_default` is set), retrying once if it fails sporadically.
  // Confirmation runs are also logged to the results file.
  auto run = [&](uint32_t load, bool use_default, bool confirm) {
    for (uint32_t attempt = 0; attempt < 2; ++attempt) {
      if (use_default) {
        loads_.erase(test_name);
        effective_loads_.erase(test_name);
      } else {
        SetLoad(test_name, load);
      }
      ++result.runs;
      result.summary = RunSustained(test_name, settings.warmup_frames,
                                    confirm ? settings.confirm_frames : settings.probe_frames, false, abort_busy_us);
      const bool passed = passes(result.summary);

      auto load_it = effective_loads_.find(test_name);
      const uint32_t run_load = load_it == effective_loads_.end() ? 0 : load_it->second;
      result.history.push_back({.load = run_load, .confirm = confirm, .passed = passed, .summary = result.summary});
      if (confirm) {
        host_.LogSustainedCapture(suite_name_, test_name, run_load, settings.warmup_frames,
                                  passed ? "confirmed" : "rejected");
      }

      if (passed || !failed_sporadically(result.summary)) {
        return passed;
      }
      PrintMsg("  Retrying %s::%s at load %lu after a sporadic failure\n", suite_name_.c_str(), test_name.c_str(),
               static_cast<unsigned long>(run_load));
    }
    return false;
  };
  auto probe = [&](uint32_t load) { return run(load, false, false); };
  // Precision of the search: stop once the passing and failing loads are within ~2% of each other.
  auto step = [](uint32_t load) { return std::max<uint32_t>(1, load / 50); };

  PrintMsg("Calibrating %s::%s\n", suite_name_.c_str(), test_name.c_str());

  // Run once without an override to find out whether the test has a load knob, and where to start. This starts from
  // the calibrated baseline if there is one, otherwise from the test's own default.
  const bool default_passed = run(0, true, false);
  auto default_load = effective_loads_.find(test_name);
  if (default_load == effective_loads_.end()) {
    result.status = "no_load";
    return result;
  }

  // Find a passing load (`low`) and a failing load (`high`) by moving away from the start in growing steps. A
  // calibrated baseline is expected to be close to the result, so the first step is the search precision and the
  // bracket is usually found in one probe. Otherwise the first step is as large as the start itself, so the load is
  // doubled (or halved) on each probe.
  const bool seeded = baseline_loads_.count(test_name) > 0;
  uint32_t low = 0;
  uint32_t high = 0;
  const uint32_t start = std::max<uint32_t>(1, default_load->second);
  if (default_passed) {
    low = start;
    uint32_t delta = seeded ? step(start) : start;
    for (uint32_t i = 0; i < kMaxDoublings && delta <= 0xFFFFFFFF - low; ++i) {
      const uint32_t candidate = low + delta;
      if (!probe(candidate)) {
        high = candidate;
        break;
      }
      low = candidate;
      delta = delta > 0x7FFFFFFF ? 0xFFFFFFFF : delta * 2;
    }
  } else {
    high = start;
    uint32_t delta = seeded ? step(start) : 0xFFFFFFFF;
    while (high > 1) {
      const uint32_t candidate = delta < high / 2 ? high - delta : high / 2;
      if (probe(candidate)) {
        low = candidate;
        break;
      }
      high = candidate;
      delta = delta > 0x7FFFFFFF ? 0xFFFFFFFF : delta * 2;
    }
    if (!low) {
      result.status = "over_budget";
      result.load = 1;
      return result;
    }
  }

  if (high) {
    while (high - low > step(low)) {
      const uint32_t mid = low + (high - low) / 2;
      if (probe(mid)) {
        low = mid;
      } else {
        high = mid;
      }
    }
  }

  // Confirm with a full-length, logged run, backing off if it fails.
  uint32_t last_confirmed_load = 0;
  for (uint32_t attempt = 0; attempt < kMaxConfirmAttempts && low; ++attempt) {
    last_confirmed_load = low;
    if (run(low, false, true)) {
      result.status = high ? "ok" : "hit_cap";
      result.load = low;
      return result;
    }
    low = low > step(low) ? low - step(low) : 0;
  }

  // Report the last load that was actually run, which matches `result.summary` and the load left set.
  result.status = "unconfirmed";
  result.load = last_confirmed_load;
  if (last_confirmed_load) {
    SetLoad(test_name, last_confirmed_load);
  }
  return result;
}

uint32_t TestSuite::GetLoad(const std::string& test_name, uint32_t default_value) const {
  uint32_t ret = default_value;
  auto it = loads_.find(test_name);
  if (it != loads_.end()) {
    ret = it->second;
  } else if (auto baseline = baseline_loads_.find(test_name); baseline != baseline_loads_.end()) {
    ret = baseline->second;
  }
  effective_loads_[test_name] = ret;
  return ret;
}

void TestSuite::SetDefaultTextureFormat() const {
  const TextureFormatInfo& texture_format = GetTextureFormatInfo(NV097_SET_TEXTURE_FORMAT_COLOR_SZ_X8R8G8B8);
  host_.SetTextureFormat(texture_format, 0);
  host_.SetDefaultTextureParams(0);
  host_.SetTextureFormat(texture_format, 1);
  host_.SetDefaultTextureParams(1);
  host_.SetTextureFormat(texture_format, 2);
  host_.SetDefaultTextureParams(2);
  host_.SetTextureFormat(texture_format, 3);
  host_.SetDefaultTextureParams(3);
}

void TestSuite::Initialize() {
  const uint32_t kFramebufferPitch = host_.GetFramebufferWidth() * 4;
  host_.SetSurfaceFormat(TestHost::SCF_A8R8G8B8, TestHost::SZF_Z16, host_.GetFramebufferWidth(),
                         host_.GetFramebufferHeight());

  {
    Pushbuffer::Begin();
    Pushbuffer::PushF(NV097_SET_EYE_POSITION, 0.0f, 0.0f, 0.0f, 1.0f);
    Pushbuffer::Push(NV097_SET_ZMIN_MAX_CONTROL, NV097_SET_ZMIN_MAX_CONTROL_CULL_NEAR_FAR_EN_TRUE |
                                                     NV097_SET_ZMIN_MAX_CONTROL_ZCLAMP_EN_CULL |
                                                     NV097_SET_ZMIN_MAX_CONTROL_CULL_IGNORE_W_FALSE);
    Pushbuffer::Push(NV097_SET_SURFACE_PITCH, SET_MASK(NV097_SET_SURFACE_PITCH_COLOR, kFramebufferPitch) |
                                                  SET_MASK(NV097_SET_SURFACE_PITCH_ZETA, kFramebufferPitch));
    Pushbuffer::Push(NV097_SET_SURFACE_CLIP_HORIZONTAL, host_.GetFramebufferWidth() << 16);
    Pushbuffer::Push(NV097_SET_SURFACE_CLIP_VERTICAL, host_.GetFramebufferHeight() << 16);

    Pushbuffer::Push(NV097_SET_LIGHTING_ENABLE, false);
    Pushbuffer::Push(NV097_SET_SPECULAR_ENABLE, false);
    Pushbuffer::Push(NV097_SET_LIGHT_CONTROL, NV097_SET_LIGHT_CONTROL_V_ALPHA_FROM_MATERIAL_SPECULAR |
                                                  NV097_SET_LIGHT_CONTROL_V_SEPARATE_SPECULAR);
    Pushbuffer::Push(NV097_SET_LIGHT_ENABLE_MASK, NV097_SET_LIGHT_ENABLE_MASK_LIGHT0_OFF);
    Pushbuffer::Push(NV097_SET_COLOR_MATERIAL, NV097_SET_COLOR_MATERIAL_ALL_FROM_MATERIAL);
    Pushbuffer::Push(NV097_SET_SCENE_AMBIENT_COLOR, 0x0, 0x0, 0x0);
    Pushbuffer::Push(NV097_SET_MATERIAL_EMISSION, 0x0, 0x0, 0x0);
    Pushbuffer::PushF(NV097_SET_MATERIAL_ALPHA, 1.0f);
    Pushbuffer::PushF(NV097_SET_BACK_MATERIAL_ALPHA, 1.f);

    Pushbuffer::Push(NV097_SET_LIGHT_TWO_SIDE_ENABLE, false);
    Pushbuffer::Push(NV097_SET_FRONT_POLYGON_MODE, NV097_SET_FRONT_POLYGON_MODE_V_FILL);
    Pushbuffer::Push(NV097_SET_BACK_POLYGON_MODE, NV097_SET_FRONT_POLYGON_MODE_V_FILL);

    Pushbuffer::Push(NV097_SET_POINT_PARAMS_ENABLE, false);
    Pushbuffer::Push(NV097_SET_POINT_SMOOTH_ENABLE, false);
    Pushbuffer::Push(NV097_SET_POINT_SIZE, 8);

    Pushbuffer::Push(NV097_SET_DOT_RGBMAPPING, 0);

    Pushbuffer::Push(NV097_SET_SHADE_MODEL, NV097_SET_SHADE_MODEL_SMOOTH);
    Pushbuffer::Push(NV097_SET_FLAT_SHADE_OP, NV097_SET_FLAT_SHADE_OP_VERTEX_LAST);
    Pushbuffer::End();
  }

  host_.SetWindowClipExclusive(false);
  // Note, setting the first clip region will cause the hardware to also set all subsequent regions.
  host_.SetWindowClip(host_.GetFramebufferWidth(), host_.GetFramebufferHeight());

  host_.SetBlend();

  host_.ClearInputColorCombiners();
  host_.ClearInputAlphaCombiners();
  host_.ClearOutputColorCombiners();
  host_.ClearOutputAlphaCombiners();

  host_.SetCombinerControl(1);
  host_.SetInputColorCombiner(0, TestHost::SRC_DIFFUSE, false, TestHost::MAP_UNSIGNED_IDENTITY, TestHost::SRC_ZERO,
                              false, TestHost::MAP_UNSIGNED_INVERT);
  host_.SetInputAlphaCombiner(0, TestHost::SRC_DIFFUSE, true, TestHost::MAP_UNSIGNED_IDENTITY, TestHost::SRC_ZERO,
                              false, TestHost::MAP_UNSIGNED_INVERT);

  host_.SetOutputColorCombiner(0, TestHost::DST_DISCARD, TestHost::DST_DISCARD, TestHost::DST_R0);
  host_.SetOutputAlphaCombiner(0, TestHost::DST_DISCARD, TestHost::DST_DISCARD, TestHost::DST_R0);

  host_.SetFinalCombiner0(TestHost::SRC_ZERO, false, false, TestHost::SRC_ZERO, false, false, TestHost::SRC_ZERO, false,
                          false, TestHost::SRC_R0);
  host_.SetFinalCombiner1(TestHost::SRC_ZERO, false, false, TestHost::SRC_ZERO, false, false, TestHost::SRC_R0, true,
                          false, /*specular_add_invert_r0*/ false, /* specular_add_invert_v1*/ false,
                          /* specular_clamp */ true);

  while (pb_busy()) {
    /* Wait for completion... */
  }

  matrix4_t identity_matrix;
  MatrixSetIdentity(identity_matrix);
  for (auto i = 0; i < 4; ++i) {
    auto& stage = host_.GetTextureStage(i);
    stage.SetUWrap(TextureStage::WRAP_CLAMP_TO_EDGE, false);
    stage.SetVWrap(TextureStage::WRAP_CLAMP_TO_EDGE, false);
    stage.SetPWrap(TextureStage::WRAP_CLAMP_TO_EDGE, false);
    stage.SetQWrap(false);

    stage.SetEnabled(false);
    stage.SetCubemapEnable(false);
    stage.SetFilter();
    stage.SetAlphaKillEnable(false);
    stage.SetColorKeyMode(TextureStage::CKM_DISABLE);
    stage.SetLODClamp(0, 4095);

    stage.SetTextureMatrixEnable(false);
    stage.SetTextureMatrix(identity_matrix);

    stage.SetTexgenS(TextureStage::TG_DISABLE);
    stage.SetTexgenT(TextureStage::TG_DISABLE);
    stage.SetTexgenR(TextureStage::TG_DISABLE);
    stage.SetTexgenQ(TextureStage::TG_DISABLE);
  }

  // TODO: Set up with TextureStage instances in host_.
  {
    Pushbuffer::Begin();
    uint32_t address = NV097_SET_TEXTURE_ADDRESS;
    uint32_t control = NV097_SET_TEXTURE_CONTROL0;
    uint32_t filter = NV097_SET_TEXTURE_FILTER;
    Pushbuffer::Push(address, 0x10101);
    Pushbuffer::Push(control, 0x3ffc0);
    Pushbuffer::Push(filter, 0x1012000);

    address += 0x40;
    control += 0x40;
    filter += 0x40;
    Pushbuffer::Push(address, 0x10101);
    Pushbuffer::Push(control, 0x3ffc0);
    Pushbuffer::Push(filter, 0x1012000);

    address += 0x40;
    control += 0x40;
    filter += 0x40;
    Pushbuffer::Push(address, 0x10101);
    Pushbuffer::Push(control, 0x3ffc0);
    Pushbuffer::Push(filter, 0x1012000);

    address += 0x40;
    control += 0x40;
    filter += 0x40;
    Pushbuffer::Push(address, 0x10101);
    Pushbuffer::Push(control, 0x3ffc0);
    Pushbuffer::Push(filter, 0x1012000);

    Pushbuffer::Push(NV097_SET_FOG_ENABLE, false);
    Pushbuffer::PushF(NV097_SET_FOG_PLANE, 0.f, 0.f, 1.f, 0.f);
    Pushbuffer::Push(NV097_SET_FOG_GEN_MODE, NV097_SET_FOG_GEN_MODE_V_PLANAR);
    Pushbuffer::Push(NV097_SET_FOG_MODE, NV097_SET_FOG_MODE_V_LINEAR);
    Pushbuffer::Push(NV097_SET_FOG_COLOR, 0xFFFFFFFF);

    Pushbuffer::Push(NV097_SET_TEXTURE_MATRIX_ENABLE, 0, 0, 0, 0);

    Pushbuffer::Push(NV097_SET_FRONT_FACE, NV097_SET_FRONT_FACE_V_CW);
    Pushbuffer::Push(NV097_SET_CULL_FACE, NV097_SET_CULL_FACE_V_BACK);
    Pushbuffer::Push(NV097_SET_CULL_FACE_ENABLE, true);

    Pushbuffer::Push(NV097_SET_COLOR_MASK,
                     NV097_SET_COLOR_MASK_BLUE_WRITE_ENABLE | NV097_SET_COLOR_MASK_GREEN_WRITE_ENABLE |
                         NV097_SET_COLOR_MASK_RED_WRITE_ENABLE | NV097_SET_COLOR_MASK_ALPHA_WRITE_ENABLE);

    Pushbuffer::Push(NV097_SET_DEPTH_TEST_ENABLE, false);
    Pushbuffer::Push(NV097_SET_DEPTH_MASK, true);
    Pushbuffer::Push(NV097_SET_DEPTH_FUNC, NV097_SET_DEPTH_FUNC_V_LESS);
    Pushbuffer::Push(NV097_SET_STENCIL_TEST_ENABLE, false);
    Pushbuffer::Push(NV097_SET_STENCIL_MASK, 0xFF);
    // If the stencil comparison fails, leave the value in the stencil buffer alone.
    Pushbuffer::Push(NV097_SET_STENCIL_OP_FAIL, NV097_SET_STENCIL_OP_V_KEEP);
    // If the stencil comparison passes but the depth comparison fails, leave the stencil buffer alone.
    Pushbuffer::Push(NV097_SET_STENCIL_OP_ZFAIL, NV097_SET_STENCIL_OP_V_KEEP);
    // If the stencil comparison passes and the depth comparison passes, leave the stencil buffer alone.
    Pushbuffer::Push(NV097_SET_STENCIL_OP_ZPASS, NV097_SET_STENCIL_OP_V_KEEP);
    Pushbuffer::Push(NV097_SET_STENCIL_FUNC_REF, 0x7F);

    Pushbuffer::Push(NV097_SET_NORMALIZATION_ENABLE, false);

    Pushbuffer::PushF(NV097_SET_WEIGHT4F, 0.f, 0.f, 0.f, 0.f);
    Pushbuffer::PushF(NV097_SET_NORMAL3F, 0.f, 0.f, 0.f);
    Pushbuffer::Push(NV097_SET_DIFFUSE_COLOR4I, 0x00000000);
    Pushbuffer::Push(NV097_SET_SPECULAR_COLOR4I, 0x00000000);
    Pushbuffer::PushF(NV097_SET_TEXCOORD0_4F, 0.f, 0.f, 0.f, 0.f);
    Pushbuffer::PushF(NV097_SET_TEXCOORD1_4F, 0.f, 0.f, 0.f, 0.f);
    Pushbuffer::PushF(NV097_SET_TEXCOORD2_4F, 0.f, 0.f, 0.f, 0.f);
    Pushbuffer::PushF(NV097_SET_TEXCOORD3_4F, 0.f, 0.f, 0.f, 0.f);
    Pushbuffer::Push(NV097_SET_VERTEX_DATA4UB + (4 * NV2A_VERTEX_ATTR_BACK_DIFFUSE), 0xFFFFFFFF);
    Pushbuffer::Push(NV097_SET_VERTEX_DATA4UB + (4 * NV2A_VERTEX_ATTR_BACK_SPECULAR), 0);

    // Pow 16
    const float specular_params[]{-0.803673, -2.7813, 2.97762, -0.64766, -2.36199, 2.71433};
    for (uint32_t i = 0, offset = 0; i < 6; ++i, offset += 4) {
      Pushbuffer::PushF(NV097_SET_SPECULAR_PARAMS + offset, specular_params[i]);
      Pushbuffer::PushF(NV097_SET_SPECULAR_PARAMS_BACK + offset, 0);
    }
    Pushbuffer::End();
  }

  host_.SetDefaultViewportAndFixedFunctionMatrices();
  host_.SetDepthBufferFloatMode(false);

  host_.SetVertexShaderProgram(nullptr);
  SetDefaultTextureFormat();
  host_.SetTextureStageEnabled(0, false);
  host_.SetTextureStageEnabled(1, false);
  host_.SetTextureStageEnabled(2, false);
  host_.SetTextureStageEnabled(3, false);
  host_.SetShaderStageProgram(TestHost::STAGE_NONE);
  host_.SetShaderStageInput(0, 0);

  host_.ClearAllVertexAttributeStrideOverrides();
}

TestHost::ProfileResults TestSuite::Profile(const std::string& test_name, uint32_t num_iterations,
                                            const std::function<void(void)>& body) const {
  TestHost::ProfileResults ret{
      .iterations = num_iterations,
      .total_time_microseconds = 0xFFFFFFFF,
      .average_time_microseconds = 0xFFFFFFFF,
      .maximum_time_microseconds = 0,
      .minimum_time_microseconds = 0xFFFFFFFF,
  };

  if (!host_.GetSaveResults()) {
    num_iterations = 1;
  }

  auto run_times = std::make_unique<uint32_t[]>(num_iterations);

  // Continuous mode runs this once per frame, so it must not print: the debug output would be counted in the frame
  // time.
  if (host_.GetSaveResults()) {
    PrintMsg("Starting %s::%s\n", suite_name_.c_str(), test_name.c_str());
  }

  LARGE_INTEGER profile_start;
  LARGE_INTEGER iteration_start;

  QueryPerformanceCounter(&profile_start);

  for (auto i = 0; i < num_iterations; ++i) {
    QueryPerformanceCounter(&iteration_start);
    body();
    run_times[i] = host_.GetMicrosecondsSince(iteration_start);
  }

  if (!host_.GetSaveResults()) {
    return ret;
  }

  auto duration = host_.GetMicrosecondsSince(profile_start);
  PrintMsg("  Completed '%s::%s' in %fms\n", suite_name_.c_str(), test_name.c_str(),
           static_cast<double>(duration) / 1000.f);

  ret.iterations = num_iterations;
  ret.total_time_microseconds = 0;
  for (auto i = 0; i < num_iterations; ++i) {
    auto time = run_times[i];
    ret.raw_results.emplace_back(time);
    ret.total_time_microseconds += time;
    if (time < ret.minimum_time_microseconds) {
      ret.minimum_time_microseconds = time;
    }
    if (time > ret.maximum_time_microseconds) {
      ret.maximum_time_microseconds = time;
    }
  }
  ret.average_time_microseconds = ret.total_time_microseconds / num_iterations;

  return ret;
}

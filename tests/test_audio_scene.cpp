// Audio assets and ECS integration: .sound files, mixer.json, AudioSource / AudioListener / ReverbZone / ImpactSound and the system driving the engine.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

#include "audio/audio_scene.h"
#include "audio/mixer_file.h"
#include "check.h"
using namespace ignis;
using namespace ignis::audio;

static const std::string kDir = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/";
static const std::string kMono = kDir + "mono22k.wav";  // 1 kHz sine, 0.4 s
static const std::string kTone = kDir + "tone.wav";      // 0.5 s

static EngineConfig cfg() {
  EngineConfig c;
  c.stream_thread = false;
  return c;
}
static float rms(const std::vector<float>& v, uint32_t ch, size_t from, size_t to) {
  double s = 0;
  size_t n = 0;
  for (size_t i = from; i < to && (i + 1) * 2 <= v.size(); ++i, ++n) s += double(v[i * 2 + ch]) * v[i * 2 + ch];
  return n ? float(std::sqrt(s / double(n))) : 0.f;
}

struct Rig {
  World w;
  SceneSchema schema;
  AudioComponents ac;
  PhysicsWorld ph;
  Engine eng{cfg()};
  SoundBank bank{eng, 7};
  AudioSystem sys{eng, bank, w, &ph};
  std::vector<float> out;
  Rig() { ac = register_audio_components(w, schema); }
  Entity listener(float x = 0, float y = 0, float z = 0) {
    Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
    return w.create(t, AudioListener{});
  }
  Entity source(const std::string& sound, float x, float y, float z, bool loop = true) {
    Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
    AudioSource a;
    std::snprintf(a.sound, sizeof a.sound, "%s", sound.c_str());
    a.play_on_start = 1;
    a.loop = loop ? 1 : 2;
    return w.create(t, a);
  }
  // runs the world at 60 Hz for `seconds`, appending the rendered audio to `out`
  void run(float seconds, bool physics = false) {
    for (int i = 0; i < int(seconds * 60); ++i) {
      if (physics) { ph.step(w, 1.f / 60); }
      propagate_transforms(w);
      sys.update(1.f / 60);
      auto b = eng.render_offline(800);
      out.insert(out.end(), b.begin(), b.end());
    }
  }
  size_t frames() const { return out.size() / 2; }
};

static void write_file(const std::filesystem::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

int main() {
  // ---- .sound files -------------------------------------------------------------------------------------------------------------------------
  {
    SoundDef d = sound_from_json(json::Value::parse(R"({"format":"ignis-sound","clips":["a.wav","b.wav"],"select":"shuffle","volume":[0.5,0.8],"pitch":1.2,
      "loop":true,"bus":"ambient","priority":70,"stream":"always","attenuation":{"model":"linear","min_distance":2,"max_distance":30,"rolloff":1.5},
      "doppler":0.5,"spread":0.4,"air_absorption":0,"reverb_send":2,"fade_in":0.25})"));
    CHECK(d.clips.size() == 2 && d.select == Select::Shuffle && d.volume[0] == 0.5f && d.volume[1] == 0.8f && d.pitch[0] == 1.2f && d.pitch[1] == 1.2f);
    CHECK(d.loop && d.bus == "ambient" && d.priority == 70 && d.stream == StreamMode::Always && d.rolloff == Rolloff::Linear);
    CHECK(d.min_distance == 2.f && d.max_distance == 30.f && d.rolloff_factor == 1.5f && d.doppler == 0.5f && d.spread == 0.4f && d.air_absorption == 0.f);
    CHECK(d.reverb_send == 2.f && d.fade_in_s == 0.25f);
    const SoundDef e = sound_from_json(json::Value::parse(sound_to_json(d).dump()));  // round trip
    CHECK(e.clips == d.clips && e.select == d.select && e.bus == d.bus && e.rolloff == d.rolloff && e.max_distance == d.max_distance && e.pitch[0] == 1.2f);
    auto rejects = [](const char* text, const char* needle) {
      try { sound_from_json(json::Value::parse(text)); } catch (const std::exception& ex) { return std::string(ex.what()).find(needle) != std::string::npos; }
      return false;
    };
    CHECK(rejects(R"({"clips":[]})", "clips"));
    CHECK(rejects(R"({"clip":"a.wav","vollume":1})", "vollume"));
    CHECK(rejects(R"({"clip":"a.wav","volume":[1,2,3]})", "volume"));
    CHECK(rejects(R"({"clip":"a.wav","select":"fastest"})", "random, sequence, shuffle"));
    CHECK(rejects(R"({"clip":"a.wav","attenuation":{"min_distance":5,"max_distance":2}})", "max_distance"));
    CHECK(rejects(R"({"clip":"a.wav","spread":3})", "spread"));
    CHECK(rejects(R"({"format":"scene","clip":"a.wav"})", "format"));
  }
  {
    Engine eng(cfg());
    SoundBank bank(eng, 99);
    const auto dir = std::filesystem::temp_directory_path() / "ignis_audio_scene_test";
    std::filesystem::create_directories(dir);
    std::filesystem::copy_file(kDir + "tone.wav", dir / "a.wav", std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(kDir + "tone.ogg", dir / "b.ogg", std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(kDir + "tone.flac", dir / "c.flac", std::filesystem::copy_options::overwrite_existing);
    write_file(dir / "steps.sound", R"({"clips":["a.wav","b.ogg","c.flac"],"select":"shuffle","volume":[0.5,1.0],"pitch":[0.5,2.0]})");
    write_file(dir / "seq.sound", R"({"clips":["a.wav","b.ogg","c.flac"],"select":"sequence"})");
    write_file(dir / "broken.sound", R"({"clips":["nope.wav"]})");
    const std::string steps = (dir / "steps.sound").generic_string();
    std::vector<std::string> order;
    for (int i = 0; i < 60; ++i) {
      PlayParams p;
      std::string err;
      CHECK(bank.prepare(steps, &p, {}, &err));
      CHECK(p.volume >= 0.5f && p.volume <= 1.0f && p.pitch >= 0.5f - 1e-4f && p.pitch <= 2.0f + 1e-4f);
      order.push_back(std::filesystem::path(p.clip->path).filename().string());
    }
    for (size_t i = 1; i < order.size(); ++i) CHECK(order[i] != order[i - 1]);     // shuffle never repeats back to back
    for (size_t i = 0; i + 3 <= order.size(); i += 3) CHECK(std::set<std::string>(order.begin() + long(i), order.begin() + long(i) + 3).size() == 3);  // each bag holds all three
    const std::string seq = (dir / "seq.sound").generic_string();
    for (int i = 0; i < 7; ++i) {
      PlayParams p;
      CHECK(bank.prepare(seq, &p));
      static const char* want[] = {"a.wav", "b.ogg", "c.flac"};
      CHECK(std::filesystem::path(p.clip->path).filename() == want[i % 3]);
    }
    { PlayParams p; std::string err; CHECK(!bank.prepare((dir / "broken.sound").generic_string(), &p, {}, &err) && !err.empty()); }
    { PlayParams p; std::string err; CHECK(!bank.prepare((dir / "missing.sound").generic_string(), &p, {}, &err) && err.find("missing.sound") != std::string::npos); }
    { PlayParams p; CHECK(bank.prepare(kMono, &p) && p.bus == "sfx" && p.volume == 1.f && p.pitch == 1.f && !p.loop); }  // a raw clip: implicit defaults
    // same seed, same rolls
    Engine eng2(cfg());
    SoundBank b1(eng, 5), b2(eng2, 5);
    for (int i = 0; i < 20; ++i) CHECK(b1.random01() == b2.random01());
    std::filesystem::remove_all(dir);
  }

  // ---- mixer.json -----------------------------------------------------------------------------------------------------------------------------
  {
    Engine a(cfg());
    const json::Value doc = mixer_to_json(a.graph());
    Engine b(cfg());
    for (int id : b.graph().ids()) b.graph().remove_node(id);
    std::string err;
    CHECK(apply_mixer(b, doc, &err));  // the default mixer survives a round trip through JSON
    CHECK(b.graph().ids().size() == a.graph().ids().size() && b.graph().edges().size() == a.graph().edges().size());
    CHECK(b.graph().find("duck") >= 0 && b.graph().node(b.graph().find("duck"))->param("threshold_db") == -34.f);
    CHECK(mixer_to_json(b.graph()).dump() == doc.dump());

    const char* quiet = R"({"format":"ignis-mixer","nodes":[{"name":"sfx","type":"input"},{"name":"sfx_bus","type":"gain","params":{"gain_db":-6.0206}},
      {"name":"master","type":"gain"}],"edges":[{"from":"sfx","to":"sfx_bus"},{"from":"sfx_bus","to":"master"}]})";
    Engine plain(cfg()), custom(cfg());
    CHECK(apply_mixer(custom, json::Value::parse(quiet), &err));
    auto level = [&](Engine& e) {
      PlayParams p;
      p.clip = e.load_clip(kMono);
      p.loop = true;
      e.play(p);
      auto o = e.render_offline(8000);
      return rms(o, 0, 4000, 8000);
    };
    const float la = level(plain), lb = level(custom);
    CHECK(la > 0.01f && std::fabs(lb / la - 0.5f) < 0.02f);  // -6 dB on the bus halves the amplitude (the plain mixer's limiter does not engage at this level)

    auto fails = [&](const char* text, const char* needle) {
      Engine e(cfg());
      std::string er;
      const bool ok = apply_mixer(e, json::Value::parse(text), &er);
      const bool intact = e.graph().find("sfx") >= 0 && e.graph().find("duck") >= 0;  // the default mixer is still there
      return !ok && er.find(needle) != std::string::npos && intact;
    };
    CHECK(fails(R"({"nodes":[{"name":"a","type":"gain"}]})", "master"));
    CHECK(fails(R"({"nodes":[{"name":"master","type":"gain"},{"name":"x","type":"flanger"}]})", "flanger"));
    CHECK(fails(R"({"nodes":[{"name":"master","type":"gain","params":{"volume":1}}]})", "volume"));
    CHECK(fails(R"({"nodes":[{"name":"master","type":"gain"}],"edges":[{"from":"master","to":"ghost"}]})", "ghost"));
    CHECK(fails(R"({"nodes":[{"name":"a","type":"gain"},{"name":"master","type":"gain"}],"edges":[{"from":"a","to":"master"},{"from":"master","to":"a"}]})", "cycle"));
    CHECK(fails(R"({"nodes":[{"name":"a","type":"gain"},{"name":"a","type":"gain"},{"name":"master","type":"gain"}]})", "a"));
    CHECK(fails(R"({"format":"ignis-scene","nodes":[]})", "format"));
    const auto path = std::filesystem::temp_directory_path() / "ignis_mixer_test.json";
    CHECK(save_mixer_file(custom.graph(), path.string(), &err));
    Engine c3(cfg());
    CHECK(load_mixer_file(c3, path.string(), &err) && c3.graph().find("sfx_bus") >= 0 && c3.graph().find("duck") < 0);
    CHECK(!load_mixer_file(c3, (path.string() + ".nope"), &err) && !err.empty());
    std::filesystem::remove(path);
  }

  // ---- components in JSON scenes -----------------------------------------------------------------------------------------------------------------
  {
    Rig r;
    Transform t; t.position[0] = 4;
    AudioSource a; std::snprintf(a.sound, sizeof a.sound, "sfx/door.sound"); a.volume_db = -6.f; a.pitch_semitones = 12.f; a.loop = 1; a.max_distance = 12.f;
    ReverbZone z; z.shape = uint32_t(ZoneShape::Box); z.size[1] = 3.f; z.decay_s = 4.f; z.priority = -2;
    r.w.create(t, a, z, ImpactSound{});
    const std::string text = scene_to_string(r.w, r.schema, 2, [] { SaveOptions o; o.allow_unschematized = true; return o; }());
    Rig r2;
    scene_from_string(r2.w, r2.schema, text);
    int n = 0;
    r2.w.each<AudioSource, ReverbZone>([&](Entity, AudioSource& s, ReverbZone& zz) {
      ++n;
      CHECK(std::string(s.sound) == "sfx/door.sound" && s.volume_db == -6.f && s.pitch_semitones == 12.f && s.loop == 1 && s.max_distance == 12.f);
      CHECK(zz.shape == uint32_t(ZoneShape::Box) && zz.size[1] == 3.f && zz.decay_s == 4.f && zz.priority == -2);
    });
    CHECK(n == 1);
  }

  // ---- omitted fields take the component's C++ defaults ----------------------------------------------------------------------------------------
  {
    Rig r;
    scene_from_string(r.w, r.schema, R"({"format":"ignis-scene","version":1,"entities":[{"components":{"ReverbZone":{"size":[4,4,4]},"AudioSource":{"sound":"x.sound"},
      "AudioListener":{}}}]})");
    int n = 0;
    r.w.each<ReverbZone, AudioSource>([&](Entity, ReverbZone& z, AudioSource& a) {
      ++n;
      CHECK(z.damping == 0.4f && z.predelay_ms == 15.f && z.send == 0.3f && z.blend_distance == 2.f && z.size[0] == 4.f);
      CHECK(a.volume_db == 0.f && a.pitch_semitones == 0.f && a.flat == 0 && a.no_occlusion == 0);
    });
    CHECK(n == 1);
  }

  // ---- zone weights ---------------------------------------------------------------------------------------------------------------------------
  {
    ReverbZone z; z.shape = uint32_t(ZoneShape::Sphere); z.size[0] = 5.f; z.blend_distance = 2.f;
    Mat4 m; m.m[12] = 10.f;
    const float in[3] = {12, 0, 0}, edge[3] = {16, 0, 0}, out[3] = {18, 0, 0};
    CHECK(zone_weight(z, m, in) == 1.f);
    CHECK(std::fabs(zone_weight(z, m, edge) - 0.5f) < 1e-3f);  // 1 m outside a 2 m blend: halfway
    CHECK(zone_weight(z, m, out) == 0.f);
    z.shape = uint32_t(ZoneShape::Box); z.size[0] = 2; z.size[1] = 1; z.size[2] = 3;
    const float inside[3] = {11.5f, 0.5f, -2.5f}, above[3] = {10.f, 2.f, 0.f}, far[3] = {10, 10, 0};
    CHECK(zone_weight(z, m, inside) == 1.f);
    CHECK(std::fabs(zone_weight(z, m, above) - 0.5f) < 1e-3f);  // box top at y = 1, listener 1 m above, blend 2
    CHECK(zone_weight(z, m, far) == 0.f);
    Mat4 scaled = m; scaled.m[0] = scaled.m[5] = scaled.m[10] = 2.f;  // scale doubles the box
    const float edge2[3] = {13.9f, 1.9f, 5.9f};
    CHECK(zone_weight(z, scaled, edge2) == 1.f);
  }

  // ---- sources in the world: position, pan, play flags ------------------------------------------------------------------------------------------
  {
    Rig r;
    r.listener();
    const Entity right = r.source(kMono, 3, 0, 0);
    r.run(1.f);
    const size_t n = r.frames();
    const float L = rms(r.out, 0, n / 2, n), R = rms(r.out, 1, n / 2, n);
    CHECK(R > 0.005f && L < 0.1f * R);  // a source on the listener's right comes out of the right speaker
    CHECK(r.sys.voice_of(right) != 0 && r.w.get<AudioSource>(right)->playing == 1);
    // the same source moved to the left flips the pan (the voice follows the entity)
    r.w.get<Transform>(right)->position[0] = -3;
    r.out.clear();
    r.run(0.5f);
    const size_t m = r.frames();
    const float L2 = rms(r.out, 0, m / 2, m), R2 = rms(r.out, 1, m / 2, m);
    CHECK(L2 > 0.005f && R2 < 0.1f * L2);
    // stop flag
    r.w.get<AudioSource>(right)->stop = 1;
    r.run(0.3f);
    CHECK(r.w.get<AudioSource>(right)->playing == 0);
    const size_t k = r.frames();
    CHECK(rms(r.out, 0, k - 2000, k) < 1e-4f && rms(r.out, 1, k - 2000, k) < 1e-4f);
    // play flag restarts it
    r.w.get<AudioSource>(right)->play = 1;
    r.run(0.3f);
    CHECK(r.w.get<AudioSource>(right)->playing == 1 && r.w.get<AudioSource>(right)->play == 0);
    // a source with an unknown file reports the error and keeps the system alive
    r.source("/no/such/file.wav", 0, 0, -2);
    r.run(0.1f);
    CHECK(r.sys.last_error().find("file.wav") != std::string::npos);
  }

  // ---- the listener's orientation comes from its entity ---------------------------------------------------------------------------------------------
  {
    Rig r;
    Transform t;                       // yaw -90 degrees: the listener faces +X
    t.rotation[1] = std::sin(-0.7853982f); t.rotation[3] = std::cos(-0.7853982f);
    r.w.create(t, AudioListener{});
    r.source(kMono, 4, 0, 0);          // dead ahead now
    r.run(1.f);
    const size_t n = r.frames();
    const float L = rms(r.out, 0, n / 2, n), R = rms(r.out, 1, n / 2, n);
    CHECK(L > 0.005f && std::fabs(L - R) < 0.1f * L);
  }

  // ---- occlusion ------------------------------------------------------------------------------------------------------------------------------
  {
    auto level = [&](bool wall) {
      Rig r;
      r.listener();
      const Entity s = r.source(kMono, 0, 0, -8);
      if (wall) {
        Transform t; t.position[2] = -4; t.scale[0] = 6; t.scale[1] = 6; t.scale[2] = 0.4f;
        r.w.create(t, Collider{});
      }
      r.run(1.5f);
      const size_t n = r.frames();
      return std::make_pair(rms(r.out, 0, n * 3 / 4, n) + rms(r.out, 1, n * 3 / 4, n), r.sys.occlusion_of(s));
    };
    const auto clear = level(false), blocked = level(true);
    CHECK(clear.second < 0.01f && blocked.second > 0.95f);
    CHECK(blocked.first < 0.45f * clear.first);  // 6 dB down plus a low-pass below the 1 kHz tone
    // a collider on the source's own entity does not occlude it
    Rig r;
    r.listener();
    const Entity s = r.source(kMono, 0, 0, -8);
    r.w.add(s, Collider{});
    r.run(1.f);
    CHECK(r.sys.occlusion_of(s) < 0.01f);
  }

  // ---- reverb zones -----------------------------------------------------------------------------------------------------------------------------
  {
    auto tail = [&](bool zone, float listener_x) {
      Rig r;
      r.listener(listener_x, 0, 0);
      if (zone) {
        Transform t; ReverbZone z; z.size[0] = 10.f; z.decay_s = 6.f; z.send = 1.f; z.wet_db = 0.f; z.damping = 0.1f;
        r.w.create(t, z);
      }
      r.source(kTone, 0, 0, -2, false);   // a 0.5 s one-shot
      r.run(1.8f);
      const size_t n = r.frames();
      const size_t from = size_t(48000 * 0.9), to = size_t(48000 * 1.4);
      CHECK(n > to);
      const float tail_rms = rms(r.out, 0, from, to) + rms(r.out, 1, from, to);
      Node* fx = r.eng.graph().node(r.eng.graph().find("reverb_fx"));
      return std::make_pair(tail_rms, fx->param("decay_s"));
    };
    const auto dry = tail(false, 0), wet = tail(true, 0), away = tail(true, 100);
    CHECK(dry.first < 1e-5f);                      // no zone: no send, nothing after the clip ended
    CHECK(wet.first > 20.f * (dry.first + 1e-6f) && wet.first > 1e-3f);  // inside the zone the reverb rings on
    CHECK(std::fabs(wet.second - 6.f) < 0.01f);    // the zone's character is applied to the reverb node
    CHECK(away.first < 1e-5f && std::fabs(away.second - 1.8f) < 0.01f);  // listener far outside: no zone influence
  }

  // ---- impact sounds from physics ---------------------------------------------------------------------------------------------------------------
  {
    auto plays = [&](bool with_sound) {
      Rig r;
      r.listener(0, 2, 4);
      Transform ft; ft.position[1] = -0.5f; ft.scale[0] = 40; ft.scale[2] = 40;
      r.w.create(ft, Collider{});
      Transform bt; bt.position[1] = 1.5f;
      Collider c; c.shape = uint32_t(ColliderShape::Sphere); c.size[0] = 0.5f;
      RigidBody rb;
      const Entity ball = r.w.create(bt, c, rb);
      if (with_sound) {
        ImpactSound im; std::snprintf(im.sound, sizeof im.sound, "%s", kTone.c_str()); im.min_impulse = 1.f; im.max_impulse = 8.f;
        r.w.add(ball, im);
      }
      uint32_t ended = 0;
      float first_rms = 0;
      for (int i = 0; i < 60 * 4; ++i) {
        r.run(1.f / 60.f, true);
        for (const auto& e : r.eng.take_events()) ended += e.finished ? 1u : 0u;
      }
      first_rms = rms(r.out, 0, 0, r.frames()) + rms(r.out, 1, 0, r.frames());
      return std::make_pair(ended, first_rms);
    };
    const auto mute = plays(false), loud = plays(true);
    CHECK(mute.first == 0 && mute.second < 1e-6f);
    CHECK(loud.first >= 1 && loud.first <= 4);        // the landing (and perhaps a bounce or two), never one per physics step while resting
    CHECK(loud.second > 1e-3f);
  }

  std::puts("audio_scene OK");
  return 0;
}

// See jit_module.h.
#include "jit_module.h"
#include "bytecode_jit.hpp"
#include <cstdlib>
#include <cstring>

using namespace wjit;

extern "C" uint8_t* wjit_compile_module(const WjitMethod* w, int* len, int* monitors, int** sites, int* site_count,
                                        char* why, int why_size) {
  Module mod;
  MethodIn m;
  m.code = w->code;
  m.code_length = w->code_length;
  m.max_locals = w->max_locals;
  m.descriptor = w->descriptor;
  m.is_static = w->is_static != 0;
  m.constant = [w](int bci, char& kind, int64_t& value) { return w->constant(w->ctx, bci, &kind, &value) != 0; };
  if (w->field) m.field = [w](int bci, int& offset) { return w->field(w->ctx, bci, &offset) != 0; };
  m.member = [w](int bci, std::string& d) {
    char buf[1024];
    if (!w->member(w->ctx, bci, buf, sizeof buf)) return false;
    d = buf;
    return true;
  };
  for (int i = 0; i < w->handler_count; i++) m.handlers.push_back({w->handlers[3 * i], w->handlers[3 * i + 1], w->handlers[3 * i + 2]});
  m.layout = {w->array_length, w->base_b, w->base_c, w->base_s, w->base_i, w->base_j, w->base_f, w->base_d, w->base_a,
              w->klass, w->bool_array_klass, w->resume_kind, w->resume_bci, w->resume_tos};
  m.poll_bit = w->poll_bit;
  m.poll = mod.import_func("env", "jit_poll", FuncType{{I32, I32, I32}, {I32}});
  m.op = mod.import_func("env", "jit_op", FuncType{{I32, I32, I32, I32}, {I32}});
  m.throw_ = mod.import_func("env", "jit_throw", FuncType{{I32, I32, I32, I32, I32, I32}, {}});
  m.handler = mod.import_func("env", "jit_handler", FuncType{{I32, I32}, {I32}});
  m.bail = mod.import_func("env", "jit_bail", FuncType{{I32, I32, I32}, {}});
  m.fmod = mod.import_func("env", "jit_fmod", FuncType{{F64, F64}, {F64}});
  m.resume = mod.import_func("env", "jit_resume", FuncType{{I32, I32}, {}});
  m.site_kind = mod.import_func("env", "jit_site_kind", FuncType{{I32}, {I32}});
  mod.import_memory("env", "memory", 1, 65536, true);
  Translated t = translate(m);
  if (!t.ok) {
    if (why_size > 0) { strncpy(why, t.why.c_str(), (size_t) why_size - 1); why[why_size - 1] = 0; }
    return nullptr;
  }
  mod.define(t.type, t.locals, t.body, "f");
  std::vector<uint8_t> bytes = mod.finish();
  uint8_t* out = (uint8_t*) malloc(bytes.size());
  if (out == nullptr) return nullptr;
  memcpy(out, bytes.data(), bytes.size());
  *len = (int) bytes.size();
  *monitors = t.monitors;
  *site_count = (int) t.sites.size();
  *sites = (int*) malloc(3 * sizeof(int) * (t.sites.size() + 1));
  for (size_t i = 0; i < t.sites.size(); i++) {
    (*sites)[3 * i] = t.sites[i].kind; (*sites)[3 * i + 1] = t.sites[i].bci; (*sites)[3 * i + 2] = t.sites[i].tos_words;
  }
  return out;
}

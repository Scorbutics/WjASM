// Part of jit_zero.cpp (included there, once): what the interpreter saw of a call's receivers (JitReceiver, aot_zero.hpp),
// and the callee that follows from it, which the translator may compile in place of the call.
//
// Only a guess: the code checks it at each call and makes the ordinary one when it is wrong. The counts are racy and
// two calls may share a place in the table, so what is read here is checked against what the call can reach.

JitReceiver* jit_receivers = nullptr;

// Another call's place, or another class at this call. What is there gives way once it has lost as often as it won.
void jit_receiver_other(JitReceiver* r, address pc, Klass* k) {
  if (r->pc == pc) {
    if (++r->others <= r->hits) return;
  } else if (r->pc != nullptr && (r->hits >>= 1) > 0) return;
  r->pc = nullptr;  // not half of each
  r->klass = k; r->hits = 1; r->others = 0;
  r->pc = pc;
}

static void jit_forget_receivers() {  // classes were unloaded, at a safepoint
  if (jit_receivers != nullptr) memset(jit_receivers, 0, sizeof(JitReceiver) << jit_receiver_bits);
}

// The class nine in ten of the receivers at m's pc were of; nullptr: none, or too few seen. Compiled code names it, and
// nothing takes it out of there again: so only a class that lives at least as long as m does.
static Klass* jit_usual_receiver(Method* m, address pc) {
  if (jit_receivers == nullptr) return nullptr;
  JitReceiver r = *jit_receiver_at(pc);
  if (r.pc != pc || r.klass == nullptr || r.hits < 16 || r.others > r.hits / 9) return nullptr;
  ClassLoaderData* its = r.klass->class_loader_data();
  if (its != m->method_holder()->class_loader_data() && !its->is_permanent_class_loader_data()) return nullptr;
  return r.klass->is_instance_klass() ? r.klass : nullptr;
}

// Where an interface call goes for that class; nullptr: it would throw.
static Method* jit_implementation_of(Klass* k, ResolvedMethodEntry* e) {
  Method* declared = e->method();
  if (e->is_vfinal() || !k->is_subtype_of(e->interface_klass()) || !k->is_subtype_of(declared->method_holder())) return nullptr;
  bool found;
  return InstanceKlass::cast(k)->method_at_itable_or_null(declared->method_holder(), declared->itable_index(), found);
}

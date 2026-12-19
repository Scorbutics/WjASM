// For test/stack.sh: ways to change stacks, and what only looks like one. leave_*: must be reported; stay_*: must not.
// Those that return to their caller with SP moved are stay_move_*: what calls them is what may leave.
  .arch armv8.3-a
  .text
.macro fn name
  .globl \name
  .type \name, %function
  .p2align 2
\name:
.endm
.macro save
  sub sp, sp, #0xa0
  stp x19, x20, [sp]
  stp x27, x28, [sp, #0x40]
  stp x29, x30, [sp, #0x50]
  stp d8, d9, [sp, #0x60]
.endm
.macro load
  ldp x19, x20, [sp]
  ldp x27, x28, [sp, #0x40]
  ldp x29, x30, [sp, #0x50]
  ldp d8, d9, [sp, #0x60]
  add sp, sp, #0xa0
.endm

fn leave_loaded          // SP from memory
  save
  mov x2, sp
  str x2, [x0]
  ldr x3, [x1]
  mov sp, x3
  load
  ret
fn leave_loaded_early    // the same, the load far from its use
  ldr x9, [x1]
  save
  mov x2, sp
  str x2, [x0]
  mov sp, x9
  load
  ret
fn leave_loaded_pair     // SP and the address in one load, as a jmp_buf of its own holds them
  mov x9, sp
  stp x9, x30, [x0]
  ldp x9, x30, [x1]
  mov sp, x9
  ret
fn leave_register        // SP as an argument
  save
  mov x4, sp
  mov sp, x0
  load
  mov x0, x4
  ret
fn leave_register_offset // an argument plus a constant
  add sp, x0, #0x40
  ret x1
fn leave_jump            // leaves by br
  save
  mov sp, x0
  load
  br x2
fn stay_move_tail            // leaves by a jump to another function
  mov sp, x0
  b stay_leaf
fn stay_move_one_way         // on one path only
  cbz x0, 1f
  mov sp, x0
1: ret
fn leave_kept            // through a register calls keep
  stp x29, x30, [sp, #-32]!
  str x19, [sp, #16]
  mov x19, x0
  bl stay_leaf
  mov sp, x19
  ldp x29, x30, [sp]
  ret
fn leave_frame_pointer   // through x29, which is then no frame pointer
  ldr x29, [x1]
  mov sp, x29
  ldp x29, x30, [sp], #16
  ret
fn leave_shifted         // a stack copied away and another copied in: SP moves by an amount
  stp x29, x30, [sp, #-32]!
  mov x29, sp
  bl stay_leaf
  add sp, sp, x0
  add x29, x29, x0
  bl stay_leaf
  ldp x29, x30, [sp], #32
  ret
fn stay_move_shifted_down
  sub sp, sp, x0
  ret
fn stay_move_masked
  and sp, x0, #-16
  ret

fn leave_by_helper       // SP set by a function of its own
  save
  bl stay_move_masked
  load
  ret
fn leave_by_helpers      // and by one that ends in another
  save
  bl stay_move_by_jump
  load
  ret
fn stay_move_by_jump
  b stay_move_masked
fn leave_authenticated
  paciasp
  save
  mov sp, x0
  load
  retaa

fn stay_leaf
  ret
fn stay_variable         // an array of variable size
  stp x29, x30, [sp, #-16]!
  mov x29, sp
  sub sp, sp, x0
  mov x0, sp
  bl stay_leaf
  mov sp, x29
  ldp x29, x30, [sp], #16
  ret
fn stay_variable_kept    // SP put aside in another register, or in the frame
  stp x29, x30, [sp, #-32]!
  stp x19, x20, [sp, #16]
  mov x19, sp
  sub x9, x19, x0
  mov sp, x9
  bl stay_leaf
  mov sp, x19
  mov x29, sp
  mov x9, sp
  str x9, [x29, #16]
  sub sp, sp, x1
  bl stay_leaf
  ldr x9, [x29, #16]
  mov sp, x9
  add sp, sp, #32
  ret
fn stay_other_stack      // calls a function on a given stack, and comes back
  stp x29, x30, [sp, #-16]!
  mov x29, sp
  mov sp, x1
  blr x0
  mov sp, x29
  ldp x29, x30, [sp], #16
  ret
fn stay_epilogue         // a shared end of functions: SP from its caller's frame pointer
  mov sp, x29
  ldp x29, x30, [sp], #16
  ret
fn stay_end_moved        // another: SP moved by a constant
  ldp x29, x30, [sp], #16
  ret
fn stay_aligned
  stp x29, x30, [sp, #-16]!
  mov x29, sp
  sub x9, sp, #256
  and sp, x9, #-64
  bl stay_leaf
  mov sp, x29
  ldp x29, x30, [sp], #16
  ret

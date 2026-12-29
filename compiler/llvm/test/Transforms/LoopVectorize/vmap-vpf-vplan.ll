; RUN: opt -passes=loop-vectorize -vmap-vpf-width=4 -S %s | FileCheck %s --check-prefix=IR
; RUN: opt -passes=loop-vectorize -vmap-vpf-width=4 -vmap-vpf-fold-tail=false -S %s | FileCheck %s --check-prefix=NO-FOLD
; RUN: opt -debug -debug-only=loop-vectorize -passes=loop-vectorize -vmap-vpf-width=4 -disable-output %s 2>&1 | FileCheck %s --check-prefix=PLAN
; RUN: opt -passes=loop-vectorize -vmap-vpf-width=3 -S %s | FileCheck %s --check-prefix=BAD-WIDTH
;
; This file exercises the VMAP Section 4.1 lowering in the LoopVectorizer's
; native VPlan recipe pipeline.  The artifact paths are transport records; lit
; intentionally tests the consumer-side metadata contract without invoking the
; external profiling Skill.

; IR-LABEL: define i64 @accepted(
; IR: alloca [4 x ptr]
; IR: call i32 @vmap_vpf(
; IR: vmap.runtime.fallback:
; IR: vmap.scalar.fallback = load i64
; IR: add nuw i64 %index, 4
; IR: scalar.ph:
define i64 @accepted(ptr noalias %base, i64 %n) {
entry:
  %empty = icmp eq i64 %n, 0
  br i1 %empty, label %exit, label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 17, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !0
  %acc.next = xor i64 %acc, %v
  %i.next = add nuw i64 %i, 1
  %done = icmp eq i64 %i.next, %n
  br i1 %done, label %exit, label %loop

exit:
  %result = phi i64 [ 17, %entry ], [ %acc.next, %loop ]
  ret i64 %result
}

; A legally maskable VMAP loop rounds the vector trip count up and calls
; vmap_vpf with the number of active lanes in its final partial batch.
; IR-LABEL: define void @tail_folded(
; IR: %n.rnd.up = add i64 %n, 3
; IR: call <4 x i1> @llvm.get.active.lane.mask.v4i1.i64(
; IR: call i32 @vmap_vpf(ptr {{.*}}, ptr {{.*}}, i64 %vmap.active.count{{[0-9]*}}, i64 8)
; IR: middle.block:
; IR-NEXT: br label %exit.loopexit
;
; The VMAP-specific option preserves an explicit compatibility escape hatch.
; NO-FOLD-LABEL: define void @tail_folded(
; NO-FOLD-NOT: @llvm.get.active.lane.mask
; NO-FOLD: call i32 @vmap_vpf(ptr {{.*}}, ptr {{.*}}, i64 4, i64 8)
; NO-FOLD: middle.block:
; NO-FOLD: br i1 %cmp.n, label %exit.loopexit, label %scalar.ph
define void @tail_folded(ptr noalias %ptrs, ptr noalias %out, i64 %n) {
entry:
  %empty = icmp eq i64 %n, 0
  br i1 %empty, label %exit, label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %pp = getelementptr inbounds ptr, ptr %ptrs, i64 %i
  %p = load ptr, ptr %pp, align 8
  %field = getelementptr inbounds i8, ptr %p, i64 8
  %v = load i64, ptr %field, align 8, !vecmap.pfpa !10
  %dst = getelementptr inbounds i64, ptr %out, i64 %i
  store i64 %v, ptr %dst, align 8
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

; A missing or malformed transport never enters the specialized lowering.
; IR-LABEL: define i64 @missing_mark(
; IR-NOT: call i32 @vmap_vpf(
; IR-LABEL: define i64 @malformed_mark(
; IR-NOT: call i32 @vmap_vpf(
; IR-LABEL: define i64 @lookalike_loop_mark(
; IR-NOT: call i32 @vmap_vpf(
define i64 @missing_mark(ptr noalias %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load i64, ptr %p, align 8
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %v
}

define i64 @malformed_mark(ptr noalias %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !1
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %v
}

; A path which only shares the run-root spelling is not admitted: the trusted
; prefix includes the trailing slash after "vmap-skill-experience".
define i64 @lookalike_loop_mark(ptr noalias %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !11
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %v
}

; Volatile, atomic, and dependence-unsafe marked loads fail closed.
; IR-LABEL: define i64 @volatile_mark(
; IR-NOT: call i32 @vmap_vpf(
; IR-LABEL: define i64 @atomic_mark(
; IR-NOT: call i32 @vmap_vpf(
; IR-LABEL: define i32 @i32_load(
; IR: call i32 @vmap_vpf(
; IR-LABEL: define float @float_load(
; IR: call i32 @vmap_vpf(
; IR-LABEL: define ptr @pointer_load(
; IR: call i32 @vmap_vpf(
; IR-LABEL: define <4 x i32> @fixed_vector_load(
; IR: call i32 @vmap_vpf(
; IR-LABEL: define <32 x i8> @unaligned_fixed_vector_load(
; IR: %accepted.vmap.values = alloca [4 x <32 x i8>], align 32
; IR: call i32 @vmap_vpf(
; IR-LABEL: define <4 x i32> @fixed_vector_recurrence(
; IR: call i32 @vmap_vpf(
; IR-LABEL: define void @marked_dependence(
; IR-NOT: call i32 @vmap_vpf(
define i64 @volatile_mark(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load volatile i64, ptr %p, align 8, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %v
}

define i64 @atomic_mark(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load atomic i64, ptr %p seq_cst, align 8, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %v
}

define i32 @i32_load(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i32, ptr %base, i64 %i
  %v = load i32, ptr %p, align 4, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %v
}

define float @float_load(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds float, ptr %base, i64 %i
  %v = load float, ptr %p, align 4, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret float %v
}

define ptr @pointer_load(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds ptr, ptr %base, i64 %i
  %v = load ptr, ptr %p, align 8, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret ptr %v
}

define <4 x i32> @fixed_vector_load(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds <4 x i32>, ptr %base, i64 %i
  %v = load <4 x i32>, ptr %p, align 16, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret <4 x i32> %v
}

define <32 x i8> @unaligned_fixed_vector_load(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds <32 x i8>, ptr %base, i64 %i
  %v = load <32 x i8>, ptr %p, align 1, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret <32 x i8> %v
}

define <4 x i32> @fixed_vector_recurrence(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi <4 x i32> [ zeroinitializer, %entry ], [ %sum, %loop ]
  %p = getelementptr inbounds <4 x i32>, ptr %base, i64 %i
  %v = load <4 x i32>, ptr %p, align 16, !vecmap.pfpa !0
  %v.words = bitcast <4 x i32> %v to <8 x i16>
  %shifted = shufflevector <8 x i16> %v.words, <8 x i16> zeroinitializer, <8 x i32> <i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, i32 7, i32 8>
  %product = call <4 x i32> @llvm.x86.sse2.pmadd.wd(<8 x i16> %shifted, <8 x i16> %shifted)
  %sum = add <4 x i32> %acc, %product
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret <4 x i32> %sum
}

define void @marked_dependence(ptr %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !0
  %next = add nuw i64 %i, 1
  %q = getelementptr inbounds i64, ptr %base, i64 %next
  store i64 %v, ptr %q, align 8
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; IR-LABEL: define i64 @guarded(
; IR: call i32 @vmap_vpf(
; IR: vmap.active.count
; IR: vmap.runtime.fallback:
define i64 @guarded(ptr noalias %base, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %merge ]
  %acc = phi i64 [ 9, %entry ], [ %acc.next, %merge ]
  %bit = and i64 %i, 1
  %active = icmp eq i64 %bit, 0
  br i1 %active, label %take, label %merge
take:
  %p = getelementptr inbounds i64, ptr %base, i64 %i
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !2
  br label %merge
merge:
  %selected = phi i64 [ %v, %take ], [ 0, %loop ]
  %acc.next = xor i64 %acc, %selected
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %acc.next
}

; IR-LABEL: define i64 @two_candidates(
; IR-DAG: %a.vmap.addresses = alloca [4 x ptr]
; IR-DAG: %b.vmap.addresses = alloca [4 x ptr]
; IR-COUNT-2: call i32 @vmap_vpf(
define i64 @two_candidates(ptr noalias %a, ptr noalias %b, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi i64 [ 3, %entry ], [ %acc.next, %loop ]
  %ap = getelementptr inbounds i64, ptr %a, i64 %i
  %av = load i64, ptr %ap, align 8, !vecmap.pfpa !3
  %bp = getelementptr inbounds i64, ptr %b, i64 %i
  %bv = load i64, ptr %bp, align 8, !vecmap.pfpa !4
  %pair = xor i64 %av, %bv
  %acc.next = add i64 %acc, %pair
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %acc.next
}

; Unsafe dependences confined to non-PFPA memory remain in lane-ordered scalar
; recipes.  The marked source load is independent and is the only widened op.
; IR-LABEL: define i64 @ordered_consume(
; IR: call i32 @vmap_vpf(
; IR: vmap.runtime.continue:
; IR: load i64, ptr
; IR: store i64
define i64 @ordered_consume(ptr noalias %source, ptr noalias %hist,
                            i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi i64 [ 5, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i64, ptr %source, i64 %i
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !5
  %bucket = and i64 %v, 7
  %hp = getelementptr inbounds i64, ptr %hist, i64 %bucket
  %old = load i64, ptr %hp, align 8
  %new = add i64 %old, %v
  store i64 %new, ptr %hp, align 8
  %acc.next = xor i64 %acc, %new
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %acc.next
}

; Four independent PFPA loads in a straight-line block form one native VPlan
; SESE region. Source order and one-to-one returned-value association remain
; intact; a runtime failure reloads every original address.
; IR-LABEL: define float @straight_line_region(
; IR-DAG: alloca [4 x ptr]
; IR-DAG: alloca [4 x float]
; IR: call i32 @vmap_vpf(ptr
; IR-SAME: i64 4, i64 4)
; IR: vmap.region.runtime.fallback:
; IR-COUNT-4: vmap.region.scalar.fallback{{[0-9]*}} = load float
; IR: vmap.region.runtime.continue:
define float @straight_line_region(ptr %a, ptr %b, ptr %c, ptr %d) {
entry:
  %av = load float, ptr %a, align 4, !vecmap.pfpa !6
  %bv = load float, ptr %b, align 4, !vecmap.pfpa !7
  %cv = load float, ptr %c, align 4, !vecmap.pfpa !8
  %dv = load float, ptr %d, align 4, !vecmap.pfpa !9
  %ab = fadd float %av, %bv
  %cd = fadd float %cv, %dv
  %sum = fadd float %ab, %cd
  ret float %sum
}

; The straight-line region path applies the same exact-root admission rule.
; IR-LABEL: define i64 @lookalike_straight_line_mark(
; IR-NOT: call i32 @vmap_vpf(
define i64 @lookalike_straight_line_mark(ptr %p) {
entry:
  %v = load i64, ptr %p, align 8, !vecmap.pfpa !12
  ret i64 %v
}

; A write between marked loads makes delaying the reads unsafe, so the block
; remains scalar and no region recipe is executed.
; IR-LABEL: define float @region_with_store(
; IR-NOT: call i32 @vmap_vpf(
define float @region_with_store(ptr %a, ptr %b, ptr %out) {
entry:
  %av = load float, ptr %a, align 4, !vecmap.pfpa !6
  store float %av, ptr %out, align 4
  %bv = load float, ptr %b, align 4, !vecmap.pfpa !7
  %sum = fadd float %av, %bv
  ret float %sum
}

declare <4 x i32> @llvm.x86.sse2.pmadd.wd(<8 x i16>, <8 x i16>) nounwind memory(none)

; PLAN-NOT: WIDEN-REDUCTION-PHI
; PLAN: VMAP-SCALAR-ORDERED-PHI
; PLAN: VMAP-VPF
; PLAN: value-returning-vmap_vpf/1
; PLAN: <xVFxUF> vmap.scalar.ordered
; PLAN: executed VPVMapVPFRecipe
; PLAN-NOT: WIDEN-REDUCTION-PHI
; PLAN: VMAP straight-line PFPA VPlan region
; PLAN: value-returning-vmap_vpf/1 straight-line-region lanes=4
; PLAN-COUNT-4: executed VPVMapVPFRecipe region candidate=

; BAD-WIDTH-NOT: call i32 @vmap_vpf(

!0 = !{!"PROFILED_V1", !"accepted", !"accepted", !"accepted.json", i32 10}
!1 = !{!"PROFILED_V1"}
!2 = !{!"PROFILED_V1", !"guarded", !"guarded", !"guarded.json", i32 20}
!3 = !{!"PROFILED_V1", !"two", !"a", !"two.json", i32 30}
!4 = !{!"PROFILED_V1", !"two", !"b", !"two.json", i32 31}
!5 = !{!"PROFILED_V1", !"ordered", !"ordered", !"ordered.json", i32 40}
!6 = !{!"PROFILED_V1", !"region", !"region-a", !"region.json", i32 50}
!7 = !{!"PROFILED_V1", !"region", !"region-b", !"region.json", i32 51}
!8 = !{!"PROFILED_V1", !"region", !"region-c", !"region.json", i32 52}
!9 = !{!"PROFILED_V1", !"region", !"region-d", !"region.json", i32 53}
!10 = !{!"PROFILED_V1", !"tail", !"tail", !"tail.json", i32 60}
!11 = !{!"PROFILED_V1", !"lookalike-loop", !"lookalike-loop", !"", i32 70}
!12 = !{!"PROFILED_V1", !"lookalike-region", !"lookalike-region", !"", i32 71}

@fmt = private constant [7 x i8] c"%d %d\0A\00"

declare i32 @printf(ptr, ...)
declare i32 @llvm.smin.i32(i32, i32)
declare i32 @llvm.smax.i32(i32, i32)
declare i32 @llvm.umin.i32(i32, i32)
declare i32 @llvm.umax.i32(i32, i32)
declare <2 x i32> @llvm.smin.v2i32(<2 x i32>, <2 x i32>)
declare double @llvm.fmuladd.f64(double, double, double)
declare double @llvm.fma.f64(double, double, double)
declare i32 @llvm.cttz.i32(i32, i1 immarg)

; Only the original hinted entry point should retain inlinehint.
; MINMAX-LABEL: define i32 @hinted(
; MINMAX-SAME: #[[HINT:[0-9]+]] {
; MINMAX-LABEL: define i32 @unhinted(
; MINMAX-SAME: ) {
; MINMAX-LABEL: define internal i32 @mergereg.shared(
; MINMAX-SAME: ) {
; MINMAX: attributes #[[HINT]] = { inlinehint }
define i32 @hinted(i32 %x, <2 x i32> %v) inlinehint {
  %a = call i32 @llvm.smin.i32(i32 %x, i32 -1)
  %b = call i32 @llvm.smax.i32(i32 %x, i32 1)
  %c = call i32 @llvm.umin.i32(i32 %x, i32 2)
  %d = call i32 @llvm.umax.i32(i32 %x, i32 3)
  %e = call <2 x i32> @llvm.smin.v2i32(<2 x i32> %v, <2 x i32> <i32 1, i32 -1>)
  %lane = extractelement <2 x i32> %e, i32 1
  %ab = xor i32 %a, %b
  %cd = add i32 %c, %d
  %product = mul i32 %ab, %cd
  %xf = sitofp i32 %x to double
  %fused = call double @llvm.fmuladd.f64(double %xf, double 2.0, double 1.0)
  %value = call double @llvm.fma.f64(double %fused, double 0.5, double 3.0)
  %extra = fptosi double %value to i32
  %integers = add i32 %product, %lane
  %bits = or i32 %x, 8
  %zeros = call i32 @llvm.cttz.i32(i32 %bits, i1 false)
  %adjusted = add i32 %integers, %zeros
  %result = add i32 %adjusted, %extra
  ret i32 %result
}

define i32 @unhinted(i32 %x, <2 x i32> %v) {
  %a = call i32 @llvm.smin.i32(i32 %x, i32 1)
  %b = call i32 @llvm.smax.i32(i32 %x, i32 -1)
  %c = call i32 @llvm.umin.i32(i32 %x, i32 5)
  %d = call i32 @llvm.umax.i32(i32 %x, i32 7)
  %e = call <2 x i32> @llvm.smin.v2i32(<2 x i32> %v, <2 x i32> <i32 -1, i32 1>)
  %lane = extractelement <2 x i32> %e, i32 1
  %ab = xor i32 %a, %b
  %cd = add i32 %c, %d
  %product = mul i32 %ab, %cd
  %xf = sitofp i32 %x to double
  %fused = call double @llvm.fmuladd.f64(double %xf, double 3.0, double 2.0)
  %value = call double @llvm.fma.f64(double %fused, double 0.5, double 4.0)
  %extra = fptosi double %value to i32
  %integers = add i32 %product, %lane
  %bits = or i32 %x, 16
  %zeros = call i32 @llvm.cttz.i32(i32 %bits, i1 true)
  %adjusted = add i32 %integers, %zeros
  %result = add i32 %adjusted, %extra
  ret i32 %result
}

define i32 @main(i32 %argc, ptr %argv) {
  %x = sub i32 %argc, 4
  %v = insertelement <2 x i32> zeroinitializer, i32 %x, i32 1
  %a = call i32 @hinted(i32 %x, <2 x i32> %v)
  %b = call i32 @unhinted(i32 %x, <2 x i32> %v)
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %a, i32 %b)
  ret i32 0
}

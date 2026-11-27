; Merge the entire @small function with the %body block of @larger.
; The caller of %body still owns the branch, live-out, and final return.
@trace = internal global i32 0
@fmt = private constant [10 x i8] c"%u %u %u\0A\00"

declare i32 @printf(ptr, ...)

define internal i32 @step(i32 %x, i32 %factor) noinline {
  %old = load volatile i32, ptr @trace
  %shift = shl i32 %old, 3
  %next = xor i32 %shift, %factor
  store volatile i32 %next, ptr @trace
  %result = mul i32 %x, %factor
  ret i32 %result
}

define i32 @small(i32 %x) {
  %a = call i32 @step(i32 %x, i32 3)
  %b = call i32 @step(i32 %a, i32 7)
  %c = call i32 @step(i32 %b, i32 11)
  %d = call i32 @step(i32 %c, i32 13)
  ret i32 %d
}

define i32 @larger(i1 %apply, i32 %x) {
entry:
  br i1 %apply, label %body, label %exit

body:
  %a = call i32 @step(i32 %x, i32 5)
  %b = call i32 @step(i32 %a, i32 7)
  %c = call i32 @step(i32 %b, i32 11)
  %d = call i32 @step(i32 %c, i32 13)
  br label %exit

exit:
  %value = phi i32 [ %x, %entry ], [ %d, %body ]
  %result = xor i32 %value, 61
  ret i32 %result
}

define i32 @main(i32 %argc, ptr %argv) {
  %x = sub i32 %argc, 1
  %apply = trunc i32 %x to i1
  %a = call i32 @small(i32 %x)
  %b = call i32 @larger(i1 %apply, i32 %x)
  %log = load volatile i32, ptr @trace
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %a, i32 %b, i32 %log)
  ret i32 0
}

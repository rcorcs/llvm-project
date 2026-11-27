; Merge routes:pre_a,a and routes:pre_b,b. Either selected block
; in each pair can be entered from outside the region.
@trace = internal global i32 0
@fmt = private constant [7 x i8] c"%u %u\0A\00"

declare i32 @printf(ptr, ...)

define internal i32 @step(i32 %x, i32 %factor) noinline {
  %old = load volatile i32, ptr @trace
  %shift = shl i32 %old, 3
  %next = xor i32 %shift, %factor
  store volatile i32 %next, ptr @trace
  %result = mul i32 %x, %factor
  ret i32 %result
}

define i32 @routes(i32 %x) {
entry:
  switch i32 %x, label %pre_a [
    i32 1, label %a
    i32 2, label %a
  ]

pre_a:
  %adjusted_a = add i32 %x, 101
  br label %a

a:
  %in_a = phi i32 [ %adjusted_a, %pre_a ], [ %x, %entry ], [ %x, %entry ]
  %av = call i32 @step(i32 %in_a, i32 17)
  br label %choose_b

choose_b:
  %short = trunc i32 %x to i1
  br i1 %short, label %b, label %pre_b

pre_b:
  %adjusted_b = add i32 %av, 103
  br label %b

b:
  %in_b = phi i32 [ %adjusted_b, %pre_b ], [ %av, %choose_b ]
  %bv = call i32 @step(i32 %in_b, i32 19)
  %result = add i32 %av, %bv
  ret i32 %result
}

define i32 @main(i32 %argc, ptr %argv) {
  %x = sub i32 %argc, 1
  %value = call i32 @routes(i32 %x)
  %log = load volatile i32, ptr @trace
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %value, i32 %log)
  ret i32 0
}

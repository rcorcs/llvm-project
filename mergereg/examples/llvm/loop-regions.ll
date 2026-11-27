; Merge left:head,body and right:head,body. Each region can loop or
; leave through either exit, with values from loop-carried PHIs.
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

define i32 @left(i32 %x) {
entry:
  br label %head

head:
  %i = phi i32 [ 0, %entry ], [ %next, %body ]
  %last = phi i32 [ %x, %entry ], [ %value, %body ]
  %done = icmp eq i32 %i, %x
  br i1 %done, label %normal_exit, label %body

body:
  %value = call i32 @step(i32 %last, i32 3)
  %next = add i32 %i, 1
  %early = icmp eq i32 %i, 2
  br i1 %early, label %early_exit, label %head

normal_exit:
  ret i32 %last

early_exit:
  ret i32 %value
}

define i32 @right(i32 %x) {
entry:
  br label %head

head:
  %i = phi i32 [ 0, %entry ], [ %next, %body ]
  %last = phi i32 [ %x, %entry ], [ %value, %body ]
  %done = icmp uge i32 %i, %x
  br i1 %done, label %normal_exit, label %body

body:
  %value = call i32 @step(i32 %last, i32 5)
  %next = add i32 %i, 1
  %early = icmp eq i32 %i, 3
  br i1 %early, label %early_exit, label %head

normal_exit:
  ret i32 %last

early_exit:
  ret i32 %value
}

define i32 @main(i32 %argc, ptr %argv) {
  %x = sub i32 %argc, 1
  %a = call i32 @left(i32 %x)
  %b = call i32 @right(i32 %x)
  %log = load volatile i32, ptr @trace
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %a, i32 %b, i32 %log)
  ret i32 0
}

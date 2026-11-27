; DIAMOND-LABEL: define i32 @diamond(
; DIAMOND: call i32 @step(
; DIAMOND-NOT: call i32 @step(
; DIAMOND: }
; SEQUENTIAL-LABEL: define i32 @sequential(
; SEQUENTIAL: call i32 @step(
; SEQUENTIAL-NOT: call i32 @step(
; SEQUENTIAL: }
; WHOLE-LABEL: define i32 @first(
; WHOLE: call { i32, i64 } @mergereg.shared(i1 true
; WHOLE-LABEL: define i64 @second(
; WHOLE: call { i32, i64 } @mergereg.shared(i1 false
; WHOLE-LABEL: define internal { i32, i64 } @mergereg.shared(
; WHOLE: call i32 @step(
; WHOLE-NOT: call i32 @step(
; WHOLE: }
; CROSS-LABEL: define i32 @loop_a(
; CROSS: call {{.*}} @mergereg.shared(i1 true
; CROSS-LABEL: define i32 @loop_b(
; CROSS: call {{.*}} @mergereg.shared(i1 false
; CROSS-LABEL: define internal {{.*}} @mergereg.shared(
; CROSS: call i32 @step(
; CROSS-NOT: call i32 @step(
; CROSS: }
; MIXED-LABEL: define i32 @first(
; MIXED: call {{.*}} @mergereg.shared(i1 true
; MIXED-LABEL: define i32 @loop_b(
; MIXED: call {{.*}} @mergereg.shared(i1 false
; MIXED-LABEL: define internal {{.*}} @mergereg.shared(
; MIXED: call i32 @step(
; MIXED-NOT: call i32 @step(
; MIXED: }
; MULTI-LABEL: define i32 @multi(
; MULTI: call i32 @step(
; MULTI-NOT: call i32 @step(
; MULTI: }
; PROFIT-LABEL: define i32 @profitable_a(
; PROFIT: call i32 @mergereg.shared(i1 true
; PROFIT-LABEL: define i32 @profitable_b(
; PROFIT: call i32 @mergereg.shared(i1 false
; PROFIT-LABEL: define internal i32 @mergereg.shared(
; PROFIT-COUNT-6: call i32 @step(
; PROFIT-NOT: call i32 @step(
; PROFIT: }

@log = internal global i32 0
@fmt = private constant [7 x i8] c"%u %u\0A\00"

declare i32 @printf(ptr, ...)

define internal i32 @step(i32 %value, i32 %operand) noinline {
entry:
  %old = load i32, ptr @log
  %shift = shl i32 %old, 2
  %next = xor i32 %shift, %operand
  store i32 %next, ptr @log
  %result = mul i32 %value, %operand
  ret i32 %result
}

define i32 @diamond(i1 %which, i32 %x) {
entry:
  br i1 %which, label %left, label %right

left:
  %a = call i32 @step(i32 %x, i32 3)
  %al = xor i32 %a, 5
  br label %join

right:
  %b = call i32 @step(i32 %x, i32 7)
  %br = xor i32 %b, 11
  br label %join

join:
  %out = phi i32 [ %al, %left ], [ %br, %right ]
  ret i32 %out
}

define i32 @sequential(i32 %x) {
entry:
  br label %one

one:
  %a = call i32 @step(i32 %x, i32 31)
  br label %mid

mid:
  %m = xor i32 %a, %x
  br label %two

two:
  %b = call i32 @step(i32 %m, i32 37)
  br label %out

out:
  %r = add i32 %b, %a
  ret i32 %r
}

define i32 @first(i32 %x) {
entry:
  %a = call i32 @step(i32 %x, i32 13)
  %b = xor i32 %a, 61
  ret i32 %b
}

define i64 @second(i1 %bias, i32 %x) {
entry:
  %d = select i1 %bias, i32 23, i32 29
  %a = call i32 @step(i32 %x, i32 %d)
  %b = xor i32 %a, 67
  %wide = zext i32 %b to i64
  ret i64 %wide
}

define i32 @loop_a(i32 %x) {
entry:
  %enter = icmp ne i32 %x, 0
  br i1 %enter, label %head, label %fast

head:
  %i = phi i32 [ 0, %entry ], [ %next, %body ]
  %last = phi i32 [ %x, %entry ], [ %value, %body ]
  %done = icmp eq i32 %i, %x
  br i1 %done, label %slow, label %body

body:
  %value = call i32 @step(i32 %last, i32 3)
  %next = add i32 %i, 1
  %early = icmp eq i32 %i, 2
  br i1 %early, label %fast, label %head

slow:
  ret i32 %last

fast:
  %r = phi i32 [ 99, %entry ], [ %value, %body ]
  ret i32 %r
}

define i32 @loop_b(i32 %x) {
entry:
  br label %head

head:
  %i = phi i32 [ 0, %entry ], [ %next, %body ]
  %last = phi i32 [ %x, %entry ], [ %value, %body ]
  %done = icmp uge i32 %i, %x
  br i1 %done, label %slow, label %body

body:
  %value = call i32 @step(i32 %last, i32 5)
  %next = add i32 %i, 1
  %early = icmp eq i32 %i, 3
  br i1 %early, label %fast, label %head

slow:
  ret i32 %last

fast:
  ret i32 %value
}

define i32 @multi(i32 %x) {
entry:
  switch i32 %x, label %pre_a [i32 1, label %a
                              i32 2, label %a]

pre_a:
  %adjusted_a = add i32 %x, 101
  br label %a

a:
  %input_a = phi i32 [ %adjusted_a, %pre_a ], [ %x, %entry ], [ %x, %entry ]
  %av = call i32 @step(i32 %input_a, i32 17)
  br label %dispatch_b

dispatch_b:
  %take_short = trunc i32 %x to i1
  br i1 %take_short, label %b, label %pre_b

pre_b:
  %adjusted_b = add i32 %av, 103
  br label %b

b:
  %input_b = phi i32 [ %adjusted_b, %pre_b ], [ %av, %dispatch_b ]
  %bv = call i32 @step(i32 %input_b, i32 19)
  %sum = add i32 %av, %bv
  ret i32 %sum
}

define i32 @profitable_a(i32 %x) {
  %1 = call i32 @step(i32 %x, i32 3)
  %2 = call i32 @step(i32 %1, i32 7)
  %3 = call i32 @step(i32 %2, i32 11)
  %4 = call i32 @step(i32 %3, i32 13)
  %5 = call i32 @step(i32 %4, i32 17)
  %6 = call i32 @step(i32 %5, i32 19)
  ret i32 %6
}

define i32 @profitable_b(i32 %x) {
  %1 = call i32 @step(i32 %x, i32 23)
  %2 = call i32 @step(i32 %1, i32 7)
  %3 = call i32 @step(i32 %2, i32 11)
  %4 = call i32 @step(i32 %3, i32 13)
  %5 = call i32 @step(i32 %4, i32 17)
  %6 = call i32 @step(i32 %5, i32 19)
  ret i32 %6
}

define i32 @main(i32 %argc, ptr %argv) {
entry:
  %x = sub i32 %argc, 1
  %choose = trunc i32 %x to i1
  %a = call i32 @diamond(i1 %choose, i32 %x)
  %b = call i32 @sequential(i32 %x)
  %c = call i32 @first(i32 %x)
  %wide = call i64 @second(i1 %choose, i32 %x)
  %d = trunc i64 %wide to i32
  %e = call i32 @loop_a(i32 %x)
  %f = call i32 @loop_b(i32 %x)
  %g = call i32 @multi(i32 %x)
  %p = call i32 @profitable_a(i32 %x)
  %q = call i32 @profitable_b(i32 %x)
  %ab = mul i32 %a, %b
  %cd = mul i32 %c, %d
  %ef = mul i32 %e, %f
  %h = xor i32 %ab, %cd
  %pq = xor i32 %p, %q
  %partial = xor i32 %ef, %h
  %mixed = xor i32 %pq, %g
  %result = xor i32 %partial, %mixed
  %visits = load i32, ptr @log
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %result, i32 %visits)
  ret i32 0
}

# Functions without a size, and two names for one place; built together with shapes.c.
  .text
  .globl no_size
  .type no_size, @function
no_size:
  nop
  nop
  .type local_name, @function
  .weak weak_name
  .type weak_name, @function
local_name:
weak_name:
  nop
  ret
  .size local_name, . - local_name
  .size weak_name, . - weak_name

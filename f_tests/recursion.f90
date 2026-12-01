program recursion
  use iso_fortran_env, only: real64
  implicit none
  integer, volatile :: seed,depth
  integer :: result,expected
  seed=7; depth=48
  result=walk(depth,seed+1,seed+2,seed+3,seed+4,seed+5,seed+6,seed+7,seed+8,1.25_real64,2.75_real64)
  expected=100*depth*(depth+1)+(138+10*seed)*(depth+1)
  call check(result==expected, 'recursive checksum')
  print '(a)', 'recursion completed with great success'
contains
  subroutine check(ok, label)
    logical, intent(in) :: ok
    character(*), intent(in) :: label
    if (.not. ok) then
      print '(a)', 'FAIL: '//label
      stop 1
    end if
  end subroutine
  recursive function walk(n,a,b,c,d,e,f,g,h,x,y) result(value)
    integer, intent(in) :: n,a,b,c,d,e,f,g,h
    real(real64), intent(in) :: x,y
    integer :: value,j
    integer, volatile :: local(97)
    do j=1,97
      local(j)=100*n+j+seed
    end do
    value=0
    if(n>0) value=walk(n-1,a,b,c,d,e,f,g,h,x,y)
    do j=1,97
      call check(local(j)==100*n+j+seed, 'recursive local preservation')
    end do
    value=value+local(1)+local(97)+a+b+c+d+e+f+g+h+nint(x+y)
  end function
end program

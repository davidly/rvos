program arrays
  use iso_fortran_env, only: int64
  implicit none
  integer, allocatable :: a(:,:), copy(:,:)
  integer :: i,j,ios
  integer, volatile :: seed
  integer(int64) :: total
  seed=7
  allocate(a(-3:4,2:7),stat=ios)
  call check(ios==0, 'allocate')
  call check(all(lbound(a)==[-3,2]).and.all(ubound(a)==[4,7]), 'bounds')
  do j=2,7
    do i=-3,4
      a(i,j)=100*j+i+seed
    end do
  end do
  ! Both axes have nonunit strides, and the first one runs backwards.
  call check(section_sum(a(4:-2:-2,2:7:2))==4812+12*seed, 'strided descriptor values')
  call transform(a(4:-2:-2,2:7:2))
  do j=2,7
    do i=-3,4
      if (mod(i,2)==0.and.i>=-2.and.mod(j,2)==0) then
        call check(a(i,j)==-(100*j+i+seed)+3, 'section copy back')
      else
        call check(a(i,j)==100*j+i+seed, 'untouched elements')
      end if
    end do
  end do
  copy=transpose(a)
  call check(all(shape(copy)==[6,8]), 'allocated transpose shape')
  do j=2,7
    do i=-3,4
      call check(copy(j-1,i+4)==a(i,j), 'transpose values')
    end do
  end do
  total=sum(int(a,int64))
  call check(total==12036_int64+24_int64*seed, 'array reduction')
  ! Overlap requires preserving the original right-hand side.
  a(-2:4,3)=a(-3:3,3)
  call check(all(a(-2:4,3)==[(300+i+seed,i=-3,3)]), 'overlapping assignment')
  deallocate(copy,a,stat=ios)
  call check(ios==0.and..not.allocated(a).and..not.allocated(copy), 'deallocate')
  print '(a)', 'arrays completed with great success'
contains
  subroutine check(ok, label)
    logical, intent(in) :: ok
    character(*), intent(in) :: label
    if (.not. ok) then
      print '(a)', 'FAIL: '//label
      stop 1
    end if
  end subroutine
  integer function section_sum(section) result(total)
    integer, intent(in) :: section(:,:)
    total=sum(section)
  end function
  ! A contiguous dummy forces copy-in and copy-out for this strided actual.
  subroutine transform(section)
    integer, contiguous, intent(inout) :: section(:,:)
    integer :: row,col
    call check(all(shape(section)==[4,3]), 'descriptor extents')
    do col=1,size(section,2)
      do row=1,size(section,1)
        section(row,col)=-section(row,col)+3
      end do
    end do
  end subroutine
end program

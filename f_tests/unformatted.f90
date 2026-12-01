program unformatted
  use iso_fortran_env, only: int8, int16, int32, int64, real32, real64, iostat_end
  implicit none
  integer :: u, ios, j
  integer(int8) :: a, ar
  integer(int16) :: b, br
  integer(int32) :: c, cr
  integer(int64) :: d, dr
  real(real32) :: x, xr
  real(real64) :: y, yr
  character(4) :: text
  integer, volatile :: seed
  seed=7
  a=-seed; b=-1000-seed; c=100000+seed
  d=ishft(int(seed,int64),40)+123_int64
  x=real(seed,real32)+0.25_real32; y=-real(seed,real64)-0.125_real64
  open(newunit=u, file='unformatted-records.tmp', status='replace', form='unformatted', access='sequential', iostat=ios)
  call check(ios==0, 'open sequential')
  write(u,iostat=ios) a,b,c,d,x,y
  call check(ios==0, 'write mixed record')
  write(u,iostat=ios) 'tail'
  call check(ios==0, 'write second record')
  rewind(u,iostat=ios)
  call check(ios==0, 'rewind')
  read(u,iostat=ios) ar,br,cr,dr,xr,yr
  call check(ios==0, 'read mixed record')
  call check(ar==a.and.br==b.and.cr==c.and.dr==d, 'integer record values')
  call check(xr==x.and.yr==y, 'real record values')
  read(u,iostat=ios) text
  call check(ios==0.and.text=='tail', 'read second record')
  backspace(u,iostat=ios)
  call check(ios==0, 'backspace')
  text=''
  read(u,iostat=ios) text
  call check(ios==0.and.text=='tail', 'reread second record')
  read(u,iostat=ios) text
  call check(ios==iostat_end, 'sequential EOF')
  close(u,status='delete',iostat=ios)
  call check(ios==0, 'close sequential')
  ! Stream bytes independently check the RISC-V little-endian representation.
  open(newunit=u,file='unformatted-stream.tmp',status='replace',form='unformatted',access='stream',iostat=ios)
  call check(ios==0, 'open stream')
  c=int(z'12345678',int32)
  write(u,iostat=ios) c
  call check(ios==0, 'write stream integer')
  do j=1,4
    read(u,pos=j,iostat=ios) ar
    call check(ios==0, 'read stream byte')
    call check(int(ar)==120-34*(j-1), 'little endian stream byte')
  end do
  close(u,status='delete',iostat=ios)
  call check(ios==0, 'close stream')
  print '(a)', 'unformatted completed with great success'
contains
  subroutine check(ok, label)
    logical, intent(in) :: ok
    character(*), intent(in) :: label
    if (.not. ok) then
      print '(a)', 'FAIL: '//label
      stop 1
    end if
  end subroutine
end program

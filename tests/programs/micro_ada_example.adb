with Ada.Text_IO; use Ada.Text_IO;

procedure Main is
   S : Integer := 0;
   A : Integer := 48;
   B : Integer := 18;
   T : Integer := 0;
begin
   for I in 1 .. 10 loop
      S := S + I * I;
   end loop;
   Put_Line(Integer'Image(S));
   while B /= 0 loop
      T := A mod B;
      A := B;
      B := T;
   end loop;
   Put_Line(Integer'Image(A));
end Main;

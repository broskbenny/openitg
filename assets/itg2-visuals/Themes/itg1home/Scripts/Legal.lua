local Legal = nil
local function InitLegalText()
local s =
[[
The following licenses apply to portions of
In The Groove:

StepMania ------- 

StepMania is (c) Chris Danford, Glenn Maynard, 
Ben Nordstrom, Andrew Livy, Kevin Slaughter, 
Steven Towle, Chris Gomez, Charles Lohr, 
Joshua Allen, Brian Bugh, Steve Checkoway, 
Robert Leslie, A. Schiffler, Adam Lowman, 
Lance Gilbert, Andrew Wong, David Wilson, 
Ben Anderson, Hugo Hromic M., Sean Burke, 
Ryan Dortmans, Aaron VonderHaar, Jorge Acereda, 
Avery Lee, Thad Ward. All rights reserved.

Permission is hereby granted, free of charge,
to any person obtaining a copy of this
software and associated documentation files
(the "Software"), to deal in the Software 
without restriction, including without
limitation the rights to use, copy, modify,
merge, publish, distribute, and/or sell 
copies of the Software, and to permit persons
to whom the Software is furnished to do so,
provided that the above copyright notice(s)
and this permission notice appear in all 
copies of the Software and that both the
above copyright notice(s) and this
permission notice appear in supporting 
documentation.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT
WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES
OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
PURPOSE AND NONINFRINGEMENT OF THIRD PARTY 
RIGHTS. IN NO EVENT SHALL THE COPYRIGHT
HOLDER OR HOLDERS INCLUDED IN THIS NOTICE BE
LIABLE FOR ANY CLAIM, OR ANY SPECIAL
INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY
DAMAGES WHATSOEVER RESULTING FROM LOSS OF
USE, DATA OR PROFITS, WHETHER IN AN ACTION OF
CONTRACT, NEGLIGENCE OR OTHER TORTIOUS
ACTION, ARISING OUT OF OR IN CONNECTION WITH
THE USE OR PERFORMANCE OF THIS SOFTWARE.


JPEG ------- 

This software is based in part on the work of
the Independent JPEG Group.


Ogg Vorbis, Ogg Theora -------

Copyright (c) 2002-2005, Xiph.org Foundation

Redistribution and use in source and binary
forms, with or without modification, are
permitted provided that the following conditions
are met:

- Redistributions of source code must retain the
above copyright notice, this list of conditions
and the following disclaimer.

- Redistributions in binary form must reproduce
the above copyright notice, this list of conditions
and the following disclaimer in the documentation
and/or other materials provided with the
distribution.

- Neither the name of the Xiph.org Foundation nor
the names of its contributors may be used to endorse
or promote products derived from this software
without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT
HOLDERS AND CONTRIBUTORS ``AS IS'' AND ANY
EXPRESS OR IMPLIED WARRANTIES, INCLUDING,
BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS FOR A PARTICULAR
PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL
THE FOUNDATION OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, 
EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
OF SUBSTITUTE GOODS OR SERVICES; LOSS OF
USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
OUT OF THE USE OF THIS SOFTWARE, EVEN IF
ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.


Lua ------- 

Copyright (C) 2003,2004 Tecgraf, PUC-Rio.

Permission is hereby granted, free of charge,
to any person obtaining a copy of this
software and associated documentation files
(the "Software"), to deal in the Software
without restriction, including without
limitation the rights to use, copy, modify,
merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to
permit persons to whom the Software is
furnished to do so, subject to the following
conditions:

The above copyright notice and this permission
notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT
WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES
OF MERCHANTABILITY, FITNESS FOR A PARTICULAR 
PURPOSE AND NONINFRINGEMENT.  IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE.


Cryptography ------- 

PuTTY is copyright 1997-2001 Simon Tatham.

Portions copyright Robert de Bath, Joris van
Rantwijk, Delian Delchev, Andreas Schultz,
Jeroen Massar, Wez Furlong, Nicolas Barry,
Justin Bradford, and CORE SDI S.A.

Permission is hereby granted, free of charge,
to any person obtaining a copy of this
software and associated documentation files
(the "Software"), to deal in the Software
without restriction, including without
limitation the rights to use, copy, modify,
merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to
permit persons to whom the Software is
furnished to do so, subject to the following
conditions:

The above copyright notice and this
permission notice shall be included in all
copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT
WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES
OF MERCHANTABILITY, FITNESS FOR A PARTICULAR 
PURPOSE AND NONINFRINGEMENT.  IN NO EVENT
SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR
ANY CLAIM, DAMAGES OR OTHER LIABILITY,
WHETHER IN AN ACTION OF CONTRACT, TORT OR 
OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.


Palettize library ------- 

Copyright (C) 1989, 1991 by Jef Poskanzer.
Copyright (C) 1997, 2000, 2002 by Greg
Roelofs; based on an idea by Stefan Schneider.

Permission to use, copy, modify, and
distribute this software and its
documentation for any purpose and without fee
is hereby granted, provided that the above
copyright notice appear in all copies and
that both that copyright notice and this
permission notice appear in supporting
documentation.  This software is provided "as
is" without express or implied warranty.


PCRE ------- 

Regular expression support is provided by the
PCRE library package, which is open source
software, written by Philip Hazel, and
copyright by the University of Cambridge,
England.
]]
	s = string.gsub( s, "\r\n", "\n" )
	Legal = split( "\n", s )
end

function Actor:SetLicenseLine( line )
	if not Legal then InitLegalText(); end
	if not line then return table.getn(Legal) end

	if line >= table.getn(Legal) then return nil end

	Trace(line)
	local t = Legal[line+1];
	local text = self:GetChild('Text');
	if not t then
		text:hidden(1);
		return
	end
	text:hidden(0);

	text:settext( t )
	text:diffuse( color("#FFFFFF") )
end



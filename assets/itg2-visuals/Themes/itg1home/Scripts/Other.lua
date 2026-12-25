-- Override these in other themes.
function Platform() return "generic" end
function IsHomeMode() return false end
function IsITG() 
	if ProductID() == "In The Groove" or ProductID() == "In The Groove Demo" then return true end
	return false
end
function IsDemo() 
	if ProductID() == "In The Groove Demo" then return true end
	return false
end

function HasAnySurvival() 
	local courses = SONGMAN:GetAllCourses( false )
	for i=1,table.getn(courses) do
		if courses[i]:GetGroupName() == 'Survival' then return true end
	end
	return false
end

function GetWorkoutMenuCommand()
	GAMESTATE:SetTemporaryEventMode(true)
	return "difficulty," .. GetInitialDifficulty() .. ";screen,ScreenWorkoutMenu;PlayMode,regular;SetEnv,Workout,1"
end

function ScreenEndingGetDisplayName( pn )
	if PROFILEMAN:IsPersistentProfile(pn) then return GAMESTATE:GetPlayerDisplayName(pn) end
	return THEME:GetString("ScreenEnding","No Card")
end

-- Scale an offset for widescreen.
function WideScale( n_4_3, n_16_10 )
	if n_16_10 then
		-- Extrapolate the value given the desired 4:3 and 16:10 values.
		return scale( SCREEN_WIDTH, 640, 768, n_4_3, n_16_10 );
	else
		-- Extrapolate the value given the desired 4:3 value, assuming we're
		-- filling the extra space proportionately.
		return n_4_3 * (SCREEN_WIDTH/640);
	end
end

-- If Center1Player is active (1-player, not doubles, option enabled), return Centered; otherwise
-- return Normal.
function Center1PlayerScale( Normal, Centered )
	if SCREENMAN:GetTopScreen():Center1Player() then
		return Centered
	else
		return Normal
	end
end

-- sCreditsFormat is eg. "%{steps} steps: %{author}"
function GetCreditsText( sCreditsFormat )
	local song = GAMESTATE:GetCurrentSong()
	if not song then return "" end

	local aCredits = {GAMESTATE:GetCurrentStepsCredits()}
	local sCredits = "";
	for i=1,table.getn(aCredits),2 do
		if i ~= 1 then
			sCredits = sCredits .. "\n";
		end
		sCredits = sCredits .. tsubst( sCreditsFormat, { steps = aCredits[i], author = aCredits[i+1] } );
	end
    return
		song:GetDisplayFullTitle() .. "\n" ..
		song:GetDisplayArtist() .. "\n" ..
		sCredits

end

function StopCourseEarly()
	-- Stop gameplay between songs in Fitess: Random Endless if all players have 
	-- completed their goals.
	if not IsPlayingWorkout() then return "0" end
	if GAMESTATE:GetPlayMode() ~= PLAY_MODE_ENDLESS then return "0" end
	for pn = PLAYER_1,NUM_PLAYERS-1 do
		if GAMESTATE:IsPlayerEnabled(pn) and not GAMESTATE:IsGoalComplete(pn) then return "0" end
	end
	return "1"
end

--
-- Workout
--
function IsPlayingWorkout()
	return GAMESTATE:GetEnv("Workout") == "1"
end
	
function WorkoutResetStageStats()
	STATSMAN:Reset()
end

function WorkoutGetProfileGoalType( pn )
	return PROFILEMAN:GetProfile(pn):GetGoalType()
end

function WorkoutGetStageCalories( pn )
	return STATSMAN:GetCurStageStats():GetPlayerStageStats(pn):GetCaloriesBurned()
end

function WorkoutGetTotalCalories( pn )
	return STATSMAN:GetAccumStageStats(pn):GetPlayerStageStats(pn):GetCaloriesBurned()
end

function WorkoutGetTotalSeconds( pn )
	return STATSMAN:GetAccumStageStats():GetGameplaySeconds()
end

function WorkoutGetGoalCalories( pn )
	return PROFILEMAN:GetProfile(pn):GetGoalCalories()
end

function WorkoutGetGoalSeconds( pn )
	return PROFILEMAN:GetProfile(pn):GetGoalSeconds()
end

function WorkoutGetPercentCompleteCalories( pn )
	return WorkoutGetTotalCalories(pn) / WorkoutGetGoalCalories(pn)
end

function WorkoutGetPercentCompleteSeconds( pn )
	return WorkoutGetTotalSeconds(pn) / WorkoutGetGoalSeconds(pn)
end

--
-- Options
--
function RestoreDefaults( pn )
	if pn == PLAYER_2 then
		Trace( "skip RestoreDefaults" )
		return
	end

	Trace( "RestoreDefaults" )
	
	PREFSMAN:SetPreference( "ControllerMode", 0 )
	PREFSMAN:SetPreference( "TwoControllerDoubles", false )
	PREFSMAN:SetPreference( "SongsPerPlay", 3 )
	PREFSMAN:SetPreference( "EventMode", false )
	PREFSMAN:SetPreference( "LifeDifficultyScale", 1 )

	local Table = PROFILEMAN:GetMachineProfile():GetSaved()
	Table["DefaultSort"] = GetDefaultSort()
	Table["DefaultDifficulty"] = GetDefaultDifficulty()

	PREFSMAN:SetPreference( "BGBrightness", .4 )
	PREFSMAN:SetPreference( "GlobalOffsetSeconds", 0 )
	PREFSMAN:SetPreference( "Autosave", true )
end

function SetDifficultyFrameFromSteps( Actor, pn )
	Trace( "SetDifficultyFrameFromSong" )
	local CurrentSteps = GAMESTATE:GetCurrentSteps( pn );
	if not CurrentSteps then
		return
	end

	local Difficulty = CurrentSteps:GetDifficulty()
	
	Actor:setstate( Difficulty )
end

function SetFromSongTitle( Actor )
	Trace( "SetFromSongTitle" )
	local CurrentSong = GAMESTATE:GetCurrentSong( pn );
	local Text = ""
	if CurrentSong then
		Text = CurrentSong:GetDisplayFullTitle()
	end

	Actor:settext( Text )
end

function SetRemovedText(self, port)
	local CurrentSong = GAMESTATE:GetCurrentSong()
	if CurrentSong and string.find( CurrentSong:GetDisplayFullTitle(), "Disconnected" ) then
		self:settext( "The controller in controller port " .. port .. " has been disconnected." )
		return
	end

	self:settext( "The controller in controller port " .. port .. " has been removed." )
end


function GetActual( stepsType )
	return 
		PROFILEMAN:GetMachineProfile():GetSongsActual(stepsType,DIFFICULTY_EASY)+
		PROFILEMAN:GetMachineProfile():GetSongsActual(stepsType,DIFFICULTY_MEDIUM)+
		PROFILEMAN:GetMachineProfile():GetSongsActual(stepsType,DIFFICULTY_HARD)+
		PROFILEMAN:GetMachineProfile():GetSongsActual(stepsType,DIFFICULTY_CHALLENGE)+
		PROFILEMAN:GetMachineProfile():GetCoursesActual(stepsType,COURSE_DIFFICULTY_REGULAR)+
		PROFILEMAN:GetMachineProfile():GetCoursesActual(stepsType,COURSE_DIFFICULTY_DIFFICULT)
end

function GetPossible( stepsType )
	return 
		PROFILEMAN:GetMachineProfile():GetSongsPossible(stepsType,DIFFICULTY_EASY)+
		PROFILEMAN:GetMachineProfile():GetSongsPossible(stepsType,DIFFICULTY_MEDIUM)+
		PROFILEMAN:GetMachineProfile():GetSongsPossible(stepsType,DIFFICULTY_HARD)+
		PROFILEMAN:GetMachineProfile():GetSongsPossible(stepsType,DIFFICULTY_CHALLENGE)+
		PROFILEMAN:GetMachineProfile():GetCoursesPossible(stepsType,COURSE_DIFFICULTY_REGULAR)+
		PROFILEMAN:GetMachineProfile():GetCoursesPossible(stepsType,COURSE_DIFFICULTY_DIFFICULT)
end

function GetTotalStarComplete( stepsType )
	return GetActual(stepsType) / (0.96*GetPossible(stepsType))
end

function GetTotalPercentComplete( stepsType )
	return GetActual(stepsType) / GetPossible(stepsType)
end

function GetSongsStarComplete( stepsType, difficulty )
	return PROFILEMAN:GetMachineProfile():GetSongsPercentComplete(stepsType,difficulty)/0.96
end

function GetCoursesStarComplete( stepsType, difficulty )
	return PROFILEMAN:GetMachineProfile():GetCoursesPercentComplete(stepsType,difficulty)/0.96
end

function GetExtraCredit( stepsType )
	return GetActual(stepsType) - (0.96*GetPossible(stepsType))
end

function GetMaxStarComplete( stepsType )
	return 1/0.96;
end

function Actor:applystarcompleteeffect( StepsType, actor )
		if GetTotalStarComplete(StepsType) >= 1.0 then self:diffuseshift(); self:effectcolor1(DifficultyColor(DIFFICULTY_CHALLENGE)); 
		elseif GetTotalStarComplete(StepsType) >= 0.9 then self:diffuse(color("#FF8686"));
		elseif GetTotalStarComplete(StepsType) >= 0.8 then self:diffuse(color("#F8FF86"));
		elseif GetTotalStarComplete(StepsType) >= 0.7 then self:diffuse(color("#86FF97"));
		elseif GetTotalStarComplete(StepsType) >= 0.6 then self:diffuse(color("#FF86FF"));
		end
end

-- This is overridden in the PS2 theme to set the options difficulty.
function GetInitialDifficulty()
	return "beginner"
end

function DifficultyChangingIsAvailable()
	return GAMESTATE:GetPlayMode() ~= PLAY_MODE_ENDLESS and GAMESTATE:GetPlayMode() ~= PLAY_MODE_ONI and GAMESTATE:GetSortOrder() ~= SORT_MODE_MENU
end

function ModeMenuAvailable()
	if GAMESTATE:IsCourseMode() then return false end
	--Trace( "here1" )
	if GAMESTATE:GetSortOrder() == SORT_MODE_MENU then return false end
	--Trace( "here2" )
	return true
end

function GetEditStepsText()
	local steps = GAMESTATE:GetCurrentSteps(PLAYER_1)
	if steps == nil then 
		return ""
	elseif steps:GetDifficulty() == DIFFICULTY_EDIT then 
		return steps:GetDescription()
	else 
		return DifficultyToLocalizedString(steps:GetDifficulty())
	end
end

 function ScreenTitleMenuScrollerTransform( self, offset, itemIndex, numItems )
	local index = offset - (numItems-1)/2
	local spacing = math.floor( scale( numItems, 8, 9, 38, 34 ) )
  self:y( index*spacing )
 end


function ScreenWorkoutMenuScrollerTransform( self, offset, itemIndex, numItems )
	if itemIndex >= 5 then
		self:y(SCREEN_CENTER_Y+22+24*(itemIndex-5))
		return
	end
	
	if itemIndex >= 3 then itemIndex = itemIndex-1 end
	self:y(SCREEN_CENTER_Y-98+24*itemIndex)
end

function split( delimiter, text )
	local list = {}
	local pos = 1
	while 1 do
		local first,last = string.find( text, delimiter, pos )
		if first then
			table.insert( list, string.sub(text, pos, first-1) )
			pos = last+1
		else
			table.insert( list, string.sub(text, pos) )
			break
		end
	end
	return list
end

function IsPlayingTutorial()
	local song = GAMESTATE:GetCurrentSong()
	return song and song:IsTutorial()
end

function IsSyncMachine()
	if P then return P.LoadingScreen == 'ScreenGameplaySyncMachine' end

	local topScreen = SCREENMAN:GetTopScreen()
	if topScreen then return topScreen:GetName() == 'ScreenGameplaySyncMachine' end
	
	return false
end

function ApplyGameCommandToBeginnerPlayers(gc)
	for pn = PLAYER_1,NUM_PLAYERS-1 do 
		local s = GAMESTATE:GetCurrentSteps(pn);
		if s then
			local d = s:GetDifficulty();
			if d == DIFFICULTY_BEGINNER then 
				Trace( 'P'.. (pn+1) .. ' beginner; force "' .. gc .. '"' );
				GAMESTATE:ApplyGameCommand( gc, pn )
			end
		end
	end
end

function InitQuickplay()
	if not IsSyncMachine() then
		GAMESTATE:ApplyGameCommand("PlayMode,regular;Style,single;Difficulty,challenge")
	end
end

function InitGameplay()
	if IsSyncMachine() then
		-- don't change options
	elseif not GAMESTATE:IsCourseMode() and IsPlayingTutorial() then
		GAMESTATE:ApplyGameCommand("mod,clearall,metal,c150,overhead")
	elseif IsPlayingWorkout() then
		GAMESTATE:ApplyGameCommand("mod,FailOff")
	elseif GAMESTATE:GetPlayMode()==PLAY_MODE_RAVE then
		GAMESTATE:ApplyGameCommand("mod,no boost,no brake,no wave,no expand,no boomerang,no drunk,no dizzy,no mini,no flip,no tornado,no tipsy,no hidden,no sudden,no blink,no stealth,no mirror,no left,no right,no shuffle,no supershuffle,no big,no quick,no skippy,no echo,no stomp,no wide,no planted,no floored,no twister,no mines,no nomines,no noholds,no little,no nojumps,no norolls,no nohands,no dark,no blind,no cover,no nostretch")
	elseif GAMESTATE:GetPlayMode()==PLAY_MODE_ONI then
		GAMESTATE:ApplyGameCommand("mod,FailImmediate,1.5x,lifetime,metal")
	elseif GAMESTATE:IsCourseMode() then
		GAMESTATE:ApplyGameCommand("mod,FailImmediate")
	else
		ApplyGameCommandToBeginnerPlayers( "mod,clearall,metal,c150" )
	end
end

function join( delimiter, list )
	local ret = ""
	for i = 1,table.getn(list) do 
		ret = ret .. delimiter .. list[i] 
	end
	return ret
end

function FormatNumSongsPlayed( num )
	local s = num
	if s == 1 then 
		s = s .. ' song played'
	else 
		s = s .. ' songs played'
	end
	return s
end

function JudgmentTransformCommand( self, pn, mp, iEnabledPlayerIndex, iNumEnabledPlayers, bUsingBothSides, bReverse, bCenetered )
	local x = 0
	local y = -30
	if bReverse then y = y * -1 end
	if bCentered then y = y * 2 end
	self:x( x )
	self:y( y )
end

function GetCoursesToShowRanking()
	local CoursesToShowRanking = PREFSMAN:GetPreference("CoursesToShowRanking")
	if CoursesToShowRanking ~= "" then return CoursesToShowRanking end
	return "Courses/Samples/Tournamix 4 Sample.crs,Courses/Samples/StaminaTester.crs,Courses/Samples/PlayersBest1-4.crs"
end


function GetLegalText( firstLineToGet, lastLineToGet )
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
Avery Lee. All rights reserved.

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


Tremor ------- 

Copyright (c) 2002, Xiph.org Foundation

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


ZIP ------- 

Copyright (c) 1990-2002 Info-ZIP.  All rights
reserved.

For the purposes of this copyright and
license, "Info-ZIP" is defined as the
following set of individuals:

Mark Adler, John Bush, Karl Davis, Harald
Denker, Jean-Michel Dubois, Jean-loup Gailly,
Hunter Goatley, Ian Gorman, Chris Herborth,
Dirk Haase, Greg Hartwig, Robert Heath,
Jonathan Hudson, Paul Kienitz, David
Kirschbaum, Johnny Lee, Onno van der Linden,
Igor Mandrichenko, Steve P. Miller, Sergio
Monesi, Keith Owens, George Petrov, Greg
Roelofs, Kai Uwe Rommel, Steve Salisbury,
Dave Smith, Christian Spieler, Antoine
Verheijen, Paul von Behren, Rich Wales, Mike
White

This software is provided "as is," without
warranty of any kind, express or implied.  In
no event shall Info-ZIP or its contributors
be held liable for any direct, indirect,
incidental, special or consequential damages
arising out of the use of or inability to use
this software.

Permission is granted to anyone to use this
software for any purpose, including
commercial applications, and to alter it and
redistribute it freely, subject to the
following restrictions:

1. Redistributions of source code must retain
the above copyright notice, definition,
disclaimer, and this list of conditions.

2. Redistributions in binary form (compiled
executables) must reproduce the above
copyright notice, definition, disclaimer, and
this list of conditions in documentation
and/or other materials provided with the
distribution.  The sole exception to this
condition is redistribution of a standard
UnZipSFX binary as part of a self-extracting
archive; that is permitted without inclusion
of this license, as long as the normal
UnZipSFX banner has not been removed from the
binary or disabled.

3. Altered versions--including, but not
limited to, ports to new operating systems,
existing ports with new graphical interfaces,
and dynamic, shared, or static library
versions--must be plainly marked as such and
must not be misrepresented as being the
original source.  Such altered versions also
must not be misrepresented as being Info-ZIP
releases--including, but not limited to,
labeling of the altered versions with the
names "Info-ZIP" (or any variation thereof,
including, but not limited to, different
capitalizations), "Pocket UnZip," "WiZ" or
"MacZip" without the explicit permission of
Info-ZIP.  Such altered versions are further
prohibited from misrepresentative use of the
Zip-Bugs or Info-ZIP e-mail addresses or of
the Info-ZIP URL(s).

4. Info-ZIP retains the right to use the
names "Info-ZIP," "Zip," "UnZip," "UnZipSFX,"
"WiZ," "Pocket UnZip," "Pocket Zip," and
"MacZip" for its own source and binary
releases.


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
	local lines = split( "\n", s )
	local ret = {}
	for i = firstLineToGet,lastLineToGet do ret[i-firstLineToGet+1] = lines[i] end
	return join( "\n", ret )
end

function ScreenSelectPlayModeScrollerTransform( self, offset, itemIndex, numItems )
	local theta = offset*math.pi*2/numItems
	self:x( math.sin(theta)*200 )
	self:z( math.cos(theta)*200 )
	self:y( self:GetZ()/2.8 )
	local focus = scale( self:GetZ(), 0, 200, -1, 1 )
	focus = clamp( focus, 0, 1 )
	local zoom = scale( focus, 0, 1, 0.7, 1 )
	self:zoomx( zoom )
	self:zoomy( zoom )
end

function ScreenSelectStyle2ScrollerTransform( self, offset, itemIndex, numItems )
	local theta = offset*math.pi*2/numItems
	self:x(math.sin(theta)*200)
	self:z(math.cos(theta)*200)
	self:y(self:GetZ()/2.2-20)
	local focus=scale(self:GetZ(),0,200,-1,1)
	focus=clamp(focus,0,1)
	local focus=scale(self:GetZ(),0,200,-1,1)
	focus=clamp(focus,0,1)
	local zoom=scale(focus,0,1,0.7,1)
	self:zoomx(zoom)
	self:zoomy(zoom)
end

function ScreenUnlockScrollerTransform( self, offset, itemIndex, numItems )
	local selected = itemIndex - offset
	local lastItem = numItems-1
	local drawPos
	if selected < 7 or numItems < 15 then
		drawPos = (itemIndex-7)
	elseif selected > lastItem-7 then
		drawPos = (itemIndex-lastItem+7)
	else
		drawPos = offset
	end
	drawPos = clamp( drawPos, -8, 8 )
	self:x( drawPos*32 )
end

-- Get a metric from the currently-loading screen.  This is only valid while loading
-- an actor, such as from File or InitCommand attributes; not from commands.
function ScreenMetric( sName )
	local sClass = P.LoadingScreen;
	return THEME:GetMetric( sClass, sName )
end

function ScreenString( sName )
	local sClass = P.LoadingScreen;
	return THEME:GetString( sClass, sName )
end

-- ex:
-- tsubst( "%{percent}% Complete", { percent = "12.5" } )
-- This is enough for simple drop-ins, but not for pluralization; for a starting point for
-- that, see "http://www.gnu.org/software/gettext/manual/html_chapter/gettext_10.html#SEC150".
function tsubst( str, table )
	return (string.gsub(str, "%%{([^}]+)}", function(str) return table[str] or "(invalid substitution)" end))
end

function EvalOffsetX(pn)
	if pn == PLAYER_1 then
		return WideScale( 0, -25 )
	else
		return WideScale( 0, 25 )
	end
end

function UnlockAll()

end

-- Make-believe arcade unlock codes.  At home, just play the sound and select the song.
function ArcadeUnlock( Title )
	local s = SONGMAN:FindSong( Title )
	if s then
		GAMESTATE:SetPreferredSong( s )
	end

	SOUND:DimMusic( 0.35, 3 )

	local Path = THEME:GetPathS( '', "Unlocked " .. Title )
	SOUND:PlayOnce( Path )
end

function GetPracticeModeSubScreens()
	return
		"ScreenMiniMenuEditHelp," ..
		"ScreenMiniMenuMainMenu," ..
		"ScreenMiniMenuStepsInformation," ..
		"ScreenEditOptions"
end

function GetEditModeSubScreens()
	return
		"ScreenMiniMenuEditHelp," ..
		"ScreenMiniMenuMainMenu," ..
		"ScreenMiniMenuAreaMenu," ..
		"ScreenMiniMenuStepsInformation," ..
		"ScreenMiniMenuSongInformation," ..
		"ScreenMiniMenuCourseDisplay," ..
		"ScreenEditOptions," ..
		"ScreenPrompt"
end

function table.iappend( dest, src )
	for i,v in ipairs(src) do
		table.insert( dest, v )
	end
end

function GetGameplayProgressMeterWidth()
	return 418
end

function ApplyGainFocusTextEffect( actor, colorTable )
	actor:stoptweening()
	actor:diffuseshift()
	actor:effectperiod( 0.5 )
	ApplyGainFocusTextEffectColor( actor, colorTable )
	actor:linear( 0 )
	actor:zoom( 1.0 )
end

function ApplyGainFocusTextEffectColor( actor, colorTable )
	actor:effectcolor1( unpack(colorTable) )
	local t = { colorTable[1]/2, colorTable[2]/2, colorTable[3]/2, 1 }
	actor:effectcolor2( unpack(t) )
end

function ApplyLoseFocusTextEffect( actor )
	actor:stoptweening()
	actor:stopeffect( 0 )
	actor:linear( 0 )
	actor:zoom( 0.9 )
end
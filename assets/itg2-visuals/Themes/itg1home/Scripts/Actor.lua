function Actor:fullscreen()
	self:stretchto( SCREEN_LEFT,SCREEN_TOP,SCREEN_RIGHT,SCREEN_BOTTOM )
end

function Actor:position()
	self:stretchto( SCREEN_LEFT,SCREEN_TOP,SCREEN_RIGHT,SCREEN_BOTTOM )
end

function Actor:loop()
	self:stretchto( SCREEN_LEFT,SCREEN_TOP,SCREEN_RIGHT,SCREEN_BOTTOM )
end

function Actor:player(p)
	self:hide_if( not GAMESTATE:IsHumanPlayer(p) )
end

function Actor:header_init()
	self:settext( string.upper(ScreenString("HeaderText")) )
	self:shadowlength(4)
	self:maxwidth(400)
	self:x( math.min(400,self:GetWidth())/2 )
	self.iOnDelaySeconds = ScreenMetric("HeaderTextOnDelaySeconds")
	self.iOffDelaySeconds = ScreenMetric("HeaderTextOffDelaySeconds")
	self.bSkipOnCommand = (ScreenMetric("HeaderTextSkipOn") == "1")
	self.bSkipOffCommand = (ScreenMetric("HeaderTextSkipOff") == "1")
end

function Actor:header_on()
	self:finishtweening()
	if self.bSkipOnCommand then return end
	self:diffusealpha(1)
	self:zoomx(0)
	self:zoomy(6)
	self:sleep( self.iOnDelaySeconds )
	self:bounceend(0.3)
	self:zoom(1)
end

function Actor:header_off()
	if self.bSkipOffCommand then return end
	self:sleep( self.iOffDelaySeconds )
	self:accelerate(0.2)
	self:zoomx(2)
	self:zoomy(0)
	self:diffusealpha(0)
end

local JudgmentAngles =
{
	[TNS_Miss] = 30,
	[TNS_W5] = 10,
	[TNS_W4] = 5,
	[TNS_W3] = 3,
	[TNS_W2] = 0,
	[TNS_W1] = 0,
}

function Actor:judgment( judgment )
	local angle = JudgmentAngles[judgment]

	self.JudgmentCount = (self.JudgmentCount or 0) + 1
	if math.mod( self.JudgmentCount, 2 ) == 0 then
		angle = angle * -1
	end

	self:rotationz( angle )
end

local HoldJudgmentAngles =
{
	[HNS_Held] = 0,
	[HNS_LetGo] = 20,
}

function Actor:holdjudgment( judgment )
	local angle = HoldJudgmentAngles[judgment]

	self.HoldJudgmentCount = (self.HoldJudgmentCount or 0) + 1
	if math.mod( self.HoldJudgmentCount, 2 ) == 0 then
		angle = angle * -1
	end

	self:rotationz( angle )
end

function Actor:blinkmenuarrowdiffuse()
	self:finishtweening()
	self:zoom(1.2)
	self:linear(0.2)
	self:zoom(1)
end

function Actor:blinkmenuarrowglow()
	self:finishtweening()
	self:zoom(1.2)
	self:diffusealpha(1)
	self:linear(0.2)
	self:diffusealpha(0)
	self:zoom(1)
end

function Actor:helponcommand()
	self:stoptweening()
	self:draworder(10)
	self:maxwidth( WideScale(520/0.7) )
	self:zoomx( 0.7 )
	self:zoomy( 0 )
	self:linear( 0.3 )
	self:zoomy( 0.7 )
end

function Actor:helprighton(x, y)
	self:finishtweening()
	self:diffusealpha(1)

	self:vertspacing(6)
	self:horizalign("left")
	self:draworder(10)
	self:shadowlength(2)
	self:zoom(0.8)
	self:maxwidth(150)
	self:x( x-math.min(150,self:GetWidth())*self:GetZoomX() )
	self:y( y )

	self:diffusealpha(0)
	self:linear(0.5)
	self:diffusealpha(1)
end

function Actor:helprightoff()
	self:stopeffect();
	self:linear(0.5)
	self:diffusealpha(0)
end

function Actor:helpcenteredon()
	self:vertspacing(6)
	self:draworder(10)
	self:shadowlength(2)
	self:zoom(0.8)
	self:zoomy(0)
	self:linear(0.5)
	self:zoomy(0.8)
end

function Actor:helpcenteredoff()
	self:linear(0.5)
	self:zoomy(0)
end

-- Look up a string from the screen's class.
function Actor:GetString( sMetric )
	-- Most metric lookups happen during initialization (InitCommand).  At that point,
	-- P.LoadingScreen is set to the screen.  If you need to look up a metric later,
	-- such as in OnCommand, store LoadingScreen to self as an <Input>.
	local sClass
	if P.LoadingScreen then
		sClass = P.LoadingScreen;
	elseif self.LoadingScreen then
		sClass = self.LoadingScreen;
	end
	return THEME:GetString( sClass, sMetric )
end

-- Shortcut for "self:settext( THEME:GetString('a','b') )" or
-- "self:settext( self:GetString('b') )".
function Actor:mtext( a1, a2 )
	local sText
	if a2 then
		sText = THEME:GetString( a1, a2 )
	else
		sText = self:GetString( a1 )
	end

	self:settext( sText )
end

-- Used by "stage" graphics:
function Actor:set_stage_actors()
	local StageNum = GAMESTATE:GetCurrentStage()

	local stage = self:GetChild( StageToString(StageNum) )
	if StageNum < STAGE_1 or StageNum > STAGE_6 then
		self.MainSprite = stage
		self.SecondarySprite = nil
		return
	end

	self.MainSprite = self:GetChild('Stage')
	self.SecondarySprite = stage
end

function Actor:set_song_actors()
	local StageNum = GAMESTATE:GetLoadingCourseSongIndex()+1
	self.MainSprite = self:GetChild('Stage')
	self.SecondarySprite = self:GetChild( StageNum )
end

function Actor:update_stage_number( func )
	if func then func(self) else self:set_stage_actors() end
	local stage = self.MainSprite
	local num = self.SecondarySprite

	self:playcommandonchildren( 'Hide' )

	if not stage then
		-- demo
		return;
	end

	Trace( 'gav' );
	stage:hidden(0);

	if num then
		num:hidden(0);

		local overlap = 30
		stage:x( -num:GetWidth()/2 + overlap/2 )
		num:x( stage:GetWidth()/2 - overlap/2 )
	end
end
function Actor:play_stage_number_commands( MainCommand, SecondaryCommand )
	local Command = self:GetCommand( MainCommand )
	Command( self.MainSprite );
	if self.SecondarySprite then
		local Command = self:GetCommand( SecondaryCommand )
		Command( self.SecondarySprite );
	end
end

function Actor:ease(t, fEase)
	-- Optimizations:
	-- fEase = -100 is equivalent to TweenAccelerate.
	if fEase == -100 then
		self:accelerate(t);
		return;
	end

	-- fEase = 0 is equivalent to TweenLinear.
	if fEase == 0 then
		self:linear(t);
		return;
	end

	-- fEase = +100 is equivalent to TweenDecelerate.
	if fEase == 100 then
		self:decelerate(t);
		return;
	end

	self:tween( t, TweenBezier,
		{
			0,
			scale(fEase, -100, 100, 0/3, 2/3),
			scale(fEase, -100, 100, 1/3, 3/3),
			1
		}
	);
end



local BounceBeginBezier =
{
	0, 0,
	0.42, -0.42,
	2/3, 0.3,
	1, 1
}
function Actor:bouncebegin(t)
	self:tween( t, TweenBezier, BounceBeginBezier );
end

local BounceEndBezier =
{
	0,0,
	1/3, 0.7,
	0.58, 1.42,
	1, 1
}
function Actor:bounceend(t)
	self:tween( t, TweenBezier, BounceEndBezier );
end

local SmoothBezier =
{
	0, 0, 1, 1
}
function Actor:smooth(t)
	self:tween( t, TweenBezier, SmoothBezier );
end

-- Hide if b is true, but don't unhide if b is false.
function Actor:hide_if(b)
	if b then
		self:hidden(1)
	end
end

function ActorFrame:propagatecommand( cmd )
	self:propagate(1);
	self:playcommand(cmd);
	self:propagate(0);
end

-- Most backgrounds are 640x480.  Some are 768x480.  Stretch the 640x480 ones.
function Actor:scale_or_crop_background()
	if self:GetWidth() == 640 and self:GetHeight() == 480 then
		self:stretchto( 0,0,SCREEN_WIDTH,SCREEN_HEIGHT );
	else
		self:scaletocover( 0,0,SCREEN_WIDTH,SCREEN_HEIGHT );
	end
end

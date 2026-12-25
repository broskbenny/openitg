function PlayerColor( pn )
	if pn == PLAYER_1 then return color("#FBBE03") end	-- orange
	if pn == PLAYER_2 then return color("#56FF48") end	-- green
	return "1,1,1,1"
end

function DifficultyColor( dc )
	if dc == DIFFICULTY_BEGINNER	then return color("#E580FF") end	-- purple
	if dc == DIFFICULTY_EASY		then return color("#00FF00") end	-- green
	if dc == DIFFICULTY_MEDIUM		then return color("#FFFF00") end	-- yellow
	if dc == DIFFICULTY_HARD		then return color("#E52020") end	-- red
	if dc == DIFFICULTY_CHALLENGE	then return color("#329DD9") end	-- blue
	if dc == DIFFICULTY_EDIT		then return color("#CCCCCC") end	-- gray
	return color("#FFFFFF")
end

-- Get a color to show text on top of difficulty frames.
function ContrastingDifficultyColor( dc )
	return color("#000000")
end

function ProductColor( p )
	if p == Product_Base		then return color("#3DA1FF") end	-- blue
	if p == Product_PackA		then return color("#FE2424") end	-- red
	return color("#FF0000")
end

function BackgroundColor( i )
	if i == 0 then return color("#264D83") end
	if i == 1 then return color("#516788") end
	if i == 2 then return color("#79B4DA") end
	return color("#000000")
end

function HighlightColor( i )
	if i == 0 then return color("#0DCEFE30") end
	return color("#000000")	
end

function EndingStreakColor( i )
	if i == 0 then return color("#1575B4") end
	return color("#000000")	
end

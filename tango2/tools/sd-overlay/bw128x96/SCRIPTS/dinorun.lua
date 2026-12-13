--[[
  DINO RUN for EdgeTX: a port of the Chrome T-Rex game (chromium components/neterror/resources/
  dino_game) for the TBS Tango 2 (128x96 display).
  Install as /SCRIPTS/dinorun.lua and start it from the SD card manager with "Execute".

  Same rules and numbers as Chrome: 60 Hz game frames, speed 6 -> 13 (+0.001 per frame), jump
  physics, obstacle types and groups (1-3 cacti), random gaps, pterodactyls from speed 8.5,
  collision boxes, score (distance x 0.025) with a flash every 100 points, clouds, bumpy ground.
  The Chrome world (600 x 150 px) is drawn at half scale, sprites taken from Chrome's 1x sprite
  sheet. Not ported: night mode, the intro animation, the high score saved across sessions.

  Controls:
    ENTER          jump (press = jump, release early = short jump), start, restart
    rotary turn    short jump (hop); ENTER: quick tap = short, hold = high
    PAGE or MENU   duck (hold); in the air: drop faster
    EXIT           leave
]]

-- EdgeTX does not load the Lua "table" library: minimal replacements.
local tinsert1 = function(t, v)
  for j = #t, 1, -1 do t[j + 1] = t[j] end
  t[1] = v
end
local tremove = function(t, i)
  local n = #t
  for j = i, n - 1 do t[j] = t[j + 1] end
  t[n] = nil
end

local W = LCD_W or 128
local H = LCD_H or 96

-- Sprites: generated from Chrome's 100-offline-sprite.png with tango2/tools/dinorun_sprites.py
-- (resampled to SCALE screen pixels per Chrome pixel). Each sprite is a string of horizontal
-- runs, 3 bytes each (y, x1, x2, + 35).
-- BEGIN SPRITES
local T_STAND = { w = 26, h = 28, ox = 0, oy = 0, d = "$2:%1;&02&4;'0;(0;)0;*0;+05,09-$$-/4.$$..4/$%/-40$&0+61$'1*41662$43$44%45&36'37(28)09*-9/0:*,:00;*+;00<*+<01=*,=02" }
local T_BLINK = { w = 26, h = 28, ox = 0, oy = 0, d = "$2:%1;&0;'0;(0;)0;*0;+05,09-$$-/4.$$..4/$%/-40$&0+61$'1*41662$43$44%45&36'37(28)09*-9/0:*,:00;*+;00<*+<01=*,=02" }
local T_RUN1 = { w = 26, h = 28, ox = 0, oy = 0, d = "$2:%1;&02&4;'0;(0;)0;*0;+05,09-$$-/4.$$..4/$%/-40$&0+61$'1*41662$43$44%45&36'37(28)09*-902:*,;*+<*+=*," }
local T_RUN2 = { w = 26, h = 28, ox = 0, oy = 0, d = "$2:%1;&02&4;'0;(0;)0;*0;+05,09-$$-/4.$$..4/$%/-40$&0+61$'1*41662$43$44%45&36'37(28)09*,9/0:+,:00;,,;00<01=02" }
local T_CRASH = { w = 26, h = 28, ox = 0, oy = 0, d = "$2:%1;&02&5;'03'5;(0;)0;*0;+0;,09-$$-/4.$$..4/$%/-40$&0+61$'1*41662$43$44%45&36'37(28)09*-9/0:*,:00;*+;00<*+<01=*,=02" }
local T_DUCK1 = { w = 35, h = 28, ox = 0, oy = 0, d = "/$%/:C0$'0,609D1$;1=D2%D3&D4'D5(D6)>7*77:B8+79++9.1966:+,:.0:67;+,;./<./=.0" }
local T_DUCK2 = { w = 35, h = 28, ox = 0, oy = 0, d = "/$%/:C0$'0,609D1$;1=D2%D3&D4'D5(D6)>7*77:B8+79+.913966:+-:67;+,<++=+," }
local CS1 = { w = 10, h = 21, ox = 0, oy = 0, d = "$'(%')&')&++'')'+,(')(+,)$$)'))+,*$$*')*+,+$$+')++,,$$,',-$$-'+.$$.')/$)0%)1')2')3')4')5')6')" }
local CS2 = { w = 20, h = 21, ox = 0, oy = 0, d = "$'($13%')%13&')&++&13&55'')'+,'13'56(')(+,(13(56)$$)'))+,)./)13)56*$$*')*+,*./*13*56+$$+')++,+./+13+56,$$,',,./,13,56-$$-'+-./-15.$$.')../.13/$)/.30%)0/31')1132')2133')3134')4135')5136')613" }
local CS3 = { w = 31, h = 21, ox = 0, oy = 0, d = "$'($13$;=%')%13%;=&')&++&13&55&89&;=&@@'')'+,'13'56'89';='?@(')(+,(13(56(89(;=(?@)$$)'))+,)./)13)56)89);=)?@*$$*')*+,*./*13*56*8=*?@+$$+')++,+./+13+56+8=+?@,$$,',,./,13,56,9=,?@-$$-'+-./-15-;=-?@.$$.')../.13.;@/$)/.3/;>0%)0/30;=1')1131;=2')2132;=3')3133;=4')4134;=5')5135;=6')6136;=" }
local CL1 = { w = 15, h = 30, ox = 0, oy = 0, d = "$)+%(,&(,'(,((,)(,*(,*/0+$%+(,+.0,$&,(,,.0-$&-(,-.0.$&.(,..0/$&/(,/.00$&0(,0.01$&1(,1.02$&2(,2.03$04$/5%.6(,7(,8(,9(,:(,;(,<(,=(,>(," }
local CL2 = { w = 30, h = 30, ox = 0, oy = 0, d = "$)+$8:%(,%7;&(,&7;'(,'7;((,(7;)(,)7;*(,*/0*7;*>?+$%+(,+.0+34+7;+=?,$&,(,,.0,35,7;,=?-$&-(,-.0-35-7;-=?.$&.(,..0.35.7;.=?/$&/(,/.0/35/7;/=?0$&0(,0.003507;0=?1$&1(,1.013517;1=?2$&2(,2.023527;2=?3$033>4$/43=5%.54;6(,67;7(,77;8(,87;9(,97;:(,:7;;(,;7;<(,<7;=(,=7;>(,>7;" }
local CL3 = { w = 45, h = 30, ox = 0, oy = 0, d = "$)+$8:$GI%(,%7;%FJ&(,&7;&FJ'(,'7;'BC'FJ((,(7;(BD(FJ)(,)7;)BD)FJ*(,*/0*7;*>?*BD*FJ*MN+$%+(,+.0+34+7;+=?+BD+FJ+LN,$&,(,,.0,35,7;,=?,BD,FJ,LN-$&-(,-.0-35-7;-=?-BD-FJ-LN.$&.(,..0.35.7;.=?.BD.FJ.LN/$&/(,/.0/35/7;/=?/BD/FJ/LN0$&0(,0.003507;0=?0BJ0LN1$&1(,1.013517;1=?1CJ1LN2$&2(,2.023527;2=?2DJ2LN3$033>3FN4$/43=4FM5%.54;5FL6(,67;6FJ7(,77;7FJ8(,87;8FJ9(,97;9FJ:(,:7;:FJ;(,;7;;FJ<(,<7;<FJ=(,=7;=FJ>(,>7;>FJ" }
local P1 = { w = 28, h = 24, ox = 0, oy = 0, d = "()*)(**'++&,,%,-$4.+5/-<0.91.;2.;3.74.25.06./7./8./9.." }
local P2 = { w = 28, h = 24, ox = 0, oy = 0, d = "$--%-.&-.'-/()*(.0)(*).2*'+*.3+&,+.4,%4-$4.+5/-<0.91/;2/;307" }
local CLOUD = { w = 28, h = 8, ox = 0, oy = 0, d = "#/4$./$55%-.%57&,-&55&7:'*+':<(&*(<=)$$)&&)=>*#$*)>" }
local HZ0A = { w = 180, h = 7, ox = 0, oy = 0, d = "%#\214'DE'~\127'\171\171('((``(\144\144(\214\214)#$)@A)MM)YZ)uu)\148\149)\192\192)\195\195)\204\205" }
local HZ0B = { w = 180, h = 7, ox = 0, oy = 0, d = "%#\214'CD'\200\201(00(TT(ee(vv(\153\154(\164\165(\193\193)89)ij)\133\134)\198\198" }
local HZ1A = { w = 180, h = 7, ox = 0, oy = 0, d = "#sv$qs$wx%#q%x\131%\138\214&\132\137'DE'~\127'\171\171('((``(\144\144(\214\214)#$)@A)MM)YZ)uu)\148\149)\192\192)\195\195)\204\205" }
local HZ1B = { w = 180, h = 7, ox = 0, oy = 0, d = "#\128\131#\142\145$~\127$\131\132$\140\142$\146\147%#~%\133\139%\147\214'CD'\200\201(00(TT(ee(vv(\153\154(\164\165(\193\193)89)ij)\133\134)\198\198" }
-- END SPRITES

-- Chrome world (600 x 150 px) drawn at SCALE screen pixels per Chrome pixel. Only the
-- left part is visible (128 / SCALE Chrome pixels); the 150 rows end on the bottom line.
local SCALE = 0.6
local XO = math.floor(50 * SCALE) - 6        -- screen x = floor(x * SCALE) - XO  (T-Rex at screen x = 6)
local YO = math.floor(H - 150 * SCALE)        -- screen y = floor(y * SCALE) + YO

local FPS = 60
local MS_PER_FRAME = 1000 / FPS

-- Runner config (offline.ts, normal game mode, desktop)
local ACCELERATION = 0.001
local BG_CLOUD_SPEED = 0.2
local CLEAR_TIME = 3000
local CLOUD_FREQUENCY = 0.5
local GAMEOVER_CLEAR_TIME = 1200
local GAP_COEFFICIENT = 0.6
local MAX_CLOUDS = 6
local MAX_OBSTACLE_DUPLICATION = 2
local MAX_OBSTACLE_LENGTH = 3
local MAX_GAP_COEFFICIENT = 1.5
local MAX_SPEED = 13
local SPEED = 6
local WIDTH = 600

-- T-Rex config (trex.ts, normalJumpConfig)
local T_X = 50
local T_W = 44
local T_H = 47
local GROUND_Y = 150 - T_H - 10                  -- canvas height - height - bottomPad
local GRAVITY = 0.6
local MAX_JUMP_HEIGHT = 30
local MIN_JUMP_HEIGHT = GROUND_Y - 30
local INITIAL_JUMP_VELOCITY = -10
local DROP_VELOCITY = -5
local SPEED_DROP_COEFFICIENT = 3
local BLINK_TIMING = 7000
local MAX_BLINK_COUNT = 3

local TREX_RUN_BOXES = {
  { 22, 0, 17, 16 }, { 1, 18, 30, 9 }, { 10, 35, 14, 8 },
  { 1, 24, 29, 5 }, { 5, 30, 21, 4 }, { 9, 34, 15, 4 },
}
local TREX_DUCK_BOXES = { { 1, 18, 55, 25 } }

-- ms per animation frame (trex.ts animFrames)
local ANIM_MS = { waiting = 1000 / 3, running = 1000 / 12, crashed = 1000 / 60,
                  jumping = 1000 / 60, ducking = 1000 / 8 }

-- Obstacles (offline_sprite_definitions.ts, original game)
local TYPES = {
  { name = "cactusSmall", width = 17, height = 35, yPos = 105, multipleSpeed = 4,
    minGap = 120, minSpeed = 0, sprites = { CS1, CS2, CS3 },
    boxes = { { 0, 7, 5, 27 }, { 4, 0, 6, 34 }, { 10, 4, 7, 14 } } },
  { name = "cactusLarge", width = 25, height = 50, yPos = 90, multipleSpeed = 7,
    minGap = 120, minSpeed = 0, sprites = { CL1, CL2, CL3 },
    boxes = { { 0, 12, 7, 38 }, { 8, 0, 7, 49 }, { 13, 10, 10, 38 } } },
  { name = "pterodactyl", width = 46, height = 40, yPos = { 100, 75, 50 }, multipleSpeed = 999,
    minGap = 150, minSpeed = 8.5, frames = { P1, P2 }, frameRate = 1000 / 6, speedOffset = 0.8,
    boxes = { { 15, 15, 16, 5 }, { 18, 21, 24, 6 }, { 2, 14, 4, 3 }, { 6, 10, 4, 7 },
              { 10, 8, 6, 9 } } },
}

-- Horizon and clouds (horizon.ts, horizon_line.ts, cloud.ts)
local HORIZON_Y = 127
local HORIZON_W = 600
local BUMP_THRESHOLD = 0.3
local CLOUD_W = 46
local CLOUD_MIN_GAP = 100
local CLOUD_MAX_GAP = 400
local CLOUD_MAX_SKY = 30
local CLOUD_MIN_SKY = 71

-- Distance meter (distance_meter.ts)
local COEFFICIENT = 0.025
local ACHIEVEMENT_DISTANCE = 100
local FLASH_DURATION = 1000 / 4
local FLASH_ITERATIONS = 3

local floor = math.floor
local random = math.random

-- JavaScript Math.round
local function round(v)
  return floor(v + 0.5)
end

-------------------------------------------------------------------------------
-- Drawing
-------------------------------------------------------------------------------

local byte = string.byte

-- A sprite is a string of horizontal runs, three bytes each (y, x1, x2, all + 35), clipped
-- to the screen.
local function blit(s, x, y)
  if x > W - 1 or x + s.w <= 0 or y > H - 1 or y + s.h <= 0 then return end
  local d = s.d
  x = x - 35
  for i = 1, #d, 3 do
    local ry, rx1, rx2 = byte(d, i, i + 2)
    local yy = y + ry - 35
    if yy >= 0 and yy < H then
      local a = x + rx1
      local b = x + rx2
      if a < 0 then a = 0 end
      if b > W - 1 then b = W - 1 end
      if a <= b then lcd.drawLine(a, yy, b, yy, SOLID, 0) end
    end
  end
end

-- Draw a sprite at a position in Chrome coordinates.
local function draw(s, x, y)
  blit(s, floor(x * SCALE) - XO, floor(y * SCALE) + YO)
end

local function beep(freq, len, pause)
  if playTone then playTone(freq, len, pause or 0, PLAY_NOW or 0) end
end

-- Chrome sound effects: button press, hit, score.
local function soundPress() beep(1400, 60) end
local function soundHit()
  beep(300, 60, 10)
  beep(200, 100)
  if playHaptic then playHaptic(25, 0, PLAY_NOW or 0) end   -- units of 10 ms: 250 ms, like Chrome on mobile
end
local function soundScore()
  beep(1800, 40, 20)
  beep(1800, 40)
end

-------------------------------------------------------------------------------
-- Game state
-------------------------------------------------------------------------------

local state = "waiting"        -- waiting, playing, crashed
local activated = false        -- the horizon moves (after the first jump)
local currentSpeed = SPEED
local distanceRan = 0
local highestScore = 0
local runningTime = 0
local crashTime = 0
local lastTick = 0
local acc = 0

local trex = {}
local obstacles = {}
local obstacleHistory = {}
local clouds = {}
local hzX = { 0, HORIZON_W }
local hzType = { 0, 1 }        -- 0 = flat, 1 = bumpy half of the horizon sprite

local meter = { achievement = false, flashTimer = 0, flashIterations = 0, paint = true }

local function trexSetStatus(status)
  trex.status = status
  trex.frame = 1
  trex.timer = 0
end

local function trexReset()
  trex.y = GROUND_Y
  trex.vy = 0
  trex.jumping = false
  trex.ducking = false
  trex.speedDrop = false
  trex.jumpCount = 0
  trexSetStatus("running")
end

local function trexInit()
  trexReset()
  trex.reachedMinHeight = false
  trex.blinkTimer = 0
  trex.blinkDelay = random() * BLINK_TIMING
  trex.blinkCount = 0
  trex.blinking = false
  trexSetStatus("waiting")
end

local function startJump(speed)
  if not trex.jumping then
    trexSetStatus("jumping")
    -- Tweak the jump velocity based on the speed.
    trex.vy = INITIAL_JUMP_VELOCITY - speed / 10
    trex.jumping = true
    trex.reachedMinHeight = false
    trex.endPending = false
    trex.speedDrop = false
  end
end

local function endJump()
  if trex.reachedMinHeight then
    if trex.vy < DROP_VELOCITY then trex.vy = DROP_VELOCITY end
  else
    -- Released before the minimum height: cut the jump as soon as it gets there (Chrome
    -- ignores this, but a short tap on a key with input latency would never be "short").
    trex.endPending = true
  end
end

local function setSpeedDrop()
  trex.speedDrop = true
  trex.vy = 1
end

local function setDuck(isDucking)
  if isDucking and trex.status ~= "ducking" then
    trexSetStatus("ducking")
    trex.ducking = true
  elseif not isDucking and trex.status == "ducking" then
    trexSetStatus("running")
    trex.ducking = false
  end
end

local function updateJump(dt)
  local framesElapsed = dt / MS_PER_FRAME
  if trex.speedDrop then
    trex.y = trex.y + round(trex.vy * SPEED_DROP_COEFFICIENT * framesElapsed)
  else
    trex.y = trex.y + round(trex.vy * framesElapsed)
  end
  trex.vy = trex.vy + GRAVITY * framesElapsed

  if trex.y < MIN_JUMP_HEIGHT or trex.speedDrop then
    trex.reachedMinHeight = true
    if trex.endPending then endJump() end
  end
  if trex.y < MAX_JUMP_HEIGHT or trex.speedDrop then
    endJump()
  end
  -- Back down at ground level. Jump completed.
  if trex.y > GROUND_Y then
    trexReset()
    trex.jumpCount = trex.jumpCount + 1
  end
end

local function trexUpdate(dt)
  trex.timer = trex.timer + dt
  if trex.status == "waiting" then
    -- Blink a few times while waiting (trex.ts blink()).
    if trex.blinkCount < MAX_BLINK_COUNT then
      trex.blinkTimer = trex.blinkTimer + dt
      if trex.blinking then
        if trex.blinkTimer >= ANIM_MS.waiting then
          trex.blinking = false
          trex.blinkTimer = 0
          trex.blinkDelay = random() * BLINK_TIMING
          trex.blinkCount = trex.blinkCount + 1
        end
      elseif trex.blinkTimer >= trex.blinkDelay then
        trex.blinking = true
        trex.blinkTimer = 0
      end
    end
  elseif trex.timer >= ANIM_MS[trex.status] then
    trex.frame = (trex.frame == 1) and 2 or 1
    trex.timer = 0
  end
  if trex.speedDrop and trex.y == GROUND_Y then
    trex.speedDrop = false
    setDuck(true)
  end
end

local function drawTrex()
  local s
  local st = trex.status
  if st == "waiting" then
    s = trex.blinking and T_BLINK or T_STAND
  elseif st == "crashed" then
    s = T_CRASH
  elseif st == "jumping" then
    s = T_STAND
  elseif st == "ducking" then
    s = (trex.frame == 1) and T_DUCK1 or T_DUCK2
  else
    s = (trex.frame == 1) and T_RUN1 or T_RUN2
  end
  draw(s, T_X, trex.y)
end

-------------------------------------------------------------------------------
-- Obstacles
-------------------------------------------------------------------------------

local function newObstacle(t, speed)
  local o = { t = t, x = WIDTH + t.width, frame = 1, timer = 0,
              followingObstacleCreated = false, speedOffset = 0 }
  o.size = random(1, MAX_OBSTACLE_LENGTH)
  -- Only allow sizing if we're at the right speed.
  if o.size > 1 and t.multipleSpeed > speed then o.size = 1 end
  o.width = t.width * o.size
  if type(t.yPos) == "table" then
    o.y = t.yPos[random(1, #t.yPos)]
  else
    o.y = t.yPos
  end

  -- Copy the collision boxes; the central box is stretched for groups.
  o.boxes = {}
  for i = 1, #t.boxes do
    local b = t.boxes[i]
    o.boxes[i] = { b[1], b[2], b[3], b[4] }
  end
  if o.size > 1 then
    o.boxes[2][3] = o.width - o.boxes[1][3] - o.boxes[3][3]
    o.boxes[3][1] = o.width - o.boxes[3][3]
  end

  -- For obstacles that go at a different speed from the horizon.
  if t.speedOffset then
    o.speedOffset = (random() > 0.5) and t.speedOffset or -t.speedOffset
  end

  -- Random gap; the minimum gap gets wider as speed increases.
  local minGap = round(o.width * speed + t.minGap * GAP_COEFFICIENT)
  local maxGap = round(minGap * MAX_GAP_COEFFICIENT)
  o.gap = random(minGap, maxGap)
  return o
end

local function duplicateObstacleCheck(name)
  local duplicateCount = 0
  for i = 1, #obstacleHistory do
    duplicateCount = (obstacleHistory[i] == name) and duplicateCount + 1 or 0
  end
  return duplicateCount >= MAX_OBSTACLE_DUPLICATION
end

local function addNewObstacle(speed)
  while true do
    local t = TYPES[random(1, #TYPES)]
    if not (duplicateObstacleCheck(t.name) or speed < t.minSpeed) then
      obstacles[#obstacles + 1] = newObstacle(t, speed)
      tinsert1(obstacleHistory, t.name)
      while #obstacleHistory > MAX_OBSTACLE_DUPLICATION do
        obstacleHistory[#obstacleHistory] = nil
      end
      return
    end
  end
end

local function updateObstacles(dt, speed)
  local i = 1
  while i <= #obstacles do
    local o = obstacles[i]
    -- floor((speed * FPS / 1000) * deltaTime) with deltaTime = one 60 Hz frame
    o.x = o.x - floor((speed + o.speedOffset) * FPS / 1000 * dt + 1e-9)
    if o.t.frames then
      o.timer = o.timer + dt
      if o.timer >= o.t.frameRate then
        o.frame = (o.frame == 1) and 2 or 1
        o.timer = 0
      end
    end
    if o.x + o.width <= 0 then
      tremove(obstacles, i)
    else
      i = i + 1
    end
  end

  local last = obstacles[#obstacles]
  if last then
    if not last.followingObstacleCreated and last.x + last.width > 0
        and last.x + last.width + last.gap < WIDTH then
      addNewObstacle(speed)
      last.followingObstacleCreated = true
    end
  else
    addNewObstacle(speed)
  end
end

local function drawObstacle(o)
  if o.t.frames then
    draw(o.t.frames[o.frame], o.x, o.y)
  else
    draw(o.t.sprites[o.size], o.x, o.y)
  end
end

-- Axis-aligned box overlap (boxCompare in offline.ts)
local function overlap(ax, ay, aw, ah, bx, by, bw, bh)
  return ax < bx + bw and ax + aw > bx and ay < by + bh and ah + ay > by
end

local function checkForCollision(o)
  -- 1 px border around the t-rex and the obstacles
  local tx, ty, tw, th = T_X + 1, trex.y + 1, T_W - 2, T_H - 2
  local ox, oy, ow, oh = o.x + 1, o.y + 1, o.t.width * o.size - 2, o.t.height - 2
  if not overlap(tx, ty, tw, th, ox, oy, ow, oh) then return false end
  local tboxes = trex.ducking and TREX_DUCK_BOXES or TREX_RUN_BOXES
  for i = 1, #tboxes do
    local a = tboxes[i]
    for j = 1, #o.boxes do
      local b = o.boxes[j]
      if overlap(a[1] + tx, a[2] + ty, a[3], a[4], b[1] + ox, b[2] + oy, b[3], b[4]) then
        return true
      end
    end
  end
  return false
end

-------------------------------------------------------------------------------
-- Horizon line and clouds
-------------------------------------------------------------------------------

local function horizonReset()
  hzX[1] = 0
  hzX[2] = HORIZON_W
end

local function updateHorizonLine(dt, speed)
  local increment = floor(speed * FPS / 1000 * dt + 1e-9)
  local line1 = (hzX[1] <= 0) and 1 or 2
  local line2 = (line1 == 1) and 2 or 1
  hzX[line1] = hzX[line1] - increment
  hzX[line2] = hzX[line1] + HORIZON_W
  if hzX[line1] <= -HORIZON_W then
    hzX[line1] = hzX[line1] + HORIZON_W * 2
    hzX[line2] = hzX[line1] - HORIZON_W
    hzType[line1] = (random() > BUMP_THRESHOLD) and 1 or 0
  end
end

local function addCloud()
  clouds[#clouds + 1] = { x = WIDTH, y = random(CLOUD_MAX_SKY, CLOUD_MIN_SKY),
                          gap = random(CLOUD_MIN_GAP, CLOUD_MAX_GAP) }
end

local function updateClouds(dt, speed)
  if #clouds == 0 then
    addCloud()
    return
  end
  local step = math.ceil(BG_CLOUD_SPEED / 1000 * dt * speed)
  local i = 1
  while i <= #clouds do
    local c = clouds[i]
    c.x = c.x - step
    if c.x + CLOUD_W <= 0 then
      tremove(clouds, i)
    else
      i = i + 1
    end
  end
  local last = clouds[#clouds]
  if #clouds < MAX_CLOUDS and last and (WIDTH - last.x) > last.gap
      and CLOUD_FREQUENCY > random() then
    addCloud()
  end
end

-------------------------------------------------------------------------------
-- Score
-------------------------------------------------------------------------------

local function actualDistance(d)
  if d == 0 then return 0 end
  return round(math.ceil(d) * COEFFICIENT)
end

local function meterUpdate(dt)
  meter.paint = true
  if not meter.achievement then
    local d = actualDistance(distanceRan)
    if d > 0 and d % ACHIEVEMENT_DISTANCE == 0 then
      meter.achievement = true
      meter.flashTimer = 0
      soundScore()
    end
  elseif meter.flashIterations <= FLASH_ITERATIONS then
    meter.flashTimer = meter.flashTimer + dt
    if meter.flashTimer < FLASH_DURATION then
      meter.paint = false
    elseif meter.flashTimer > FLASH_DURATION * 2 then
      meter.flashTimer = 0
      meter.flashIterations = meter.flashIterations + 1
    end
  else
    meter.achievement = false
    meter.flashIterations = 0
    meter.flashTimer = 0
  end
end

-------------------------------------------------------------------------------
-- Game flow
-------------------------------------------------------------------------------

local function gameOver()
  soundHit()
  state = "crashed"
  meter.achievement = false
  meter.paint = true
  trexSetStatus("crashed")
  if distanceRan > highestScore then highestScore = distanceRan end
  crashTime = getTime()
end

local function restart()
  runningTime = 0
  state = "playing"
  distanceRan = 0
  currentSpeed = SPEED
  acc = 0
  lastTick = getTime()
  meter.achievement = false
  meter.flashTimer = 0
  meter.flashIterations = 0
  obstacles = {}
  horizonReset()
  trexReset()
  soundPress()
end

-- One 60 Hz frame of offline.ts update().
local function step(dt)
  if trex.jumping then updateJump(dt) end

  runningTime = runningTime + dt
  local hasObstacles = runningTime > CLEAR_TIME

  -- The first jump starts the run: the ground moves once it has landed.
  if not activated and trex.jumpCount >= 1 then
    activated = true
    runningTime = 0
    hasObstacles = false
  end

  if activated then
    updateHorizonLine(dt, currentSpeed)
    updateClouds(dt, currentSpeed)
    if hasObstacles then updateObstacles(dt, currentSpeed) end
  end

  local first = obstacles[1]
  if hasObstacles and first and checkForCollision(first) then
    gameOver()
  else
    distanceRan = distanceRan + currentSpeed * dt / MS_PER_FRAME
    if currentSpeed < MAX_SPEED then
      currentSpeed = currentSpeed + ACCELERATION
    end
    meterUpdate(dt)
  end

  if state == "playing" then trexUpdate(dt) end
end

local function init()
  if math.randomseed and getTime then math.randomseed(getTime()) end
  trexInit()
  addCloud()
  lastTick = getTime()
end

-------------------------------------------------------------------------------
-- Input
-------------------------------------------------------------------------------

local function ev(name)
  return _G[name]
end

local function is(event, ...)
  for i = 1, select("#", ...) do
    local v = ev(select(i, ...))
    if v ~= nil and event == v then return true end
  end
  return false
end

-- Jump key: ENTER (press = jump, release = short jump). The rotary also jumps (full height,
-- it has no release). Duck: PAGE or MENU held (speed drop while in the air).
local function isJumpDown(e) return is(e, "EVT_ENTER_FIRST") end
local function isJumpUp(e) return is(e, "EVT_ENTER_BREAK") end
local function isRotary(e) return is(e, "EVT_ROT_LEFT", "EVT_ROT_RIGHT") end
local function isDuckDown(e) return is(e, "EVT_PAGE_FIRST", "EVT_MENU_FIRST") end
local function isDuckUp(e) return is(e, "EVT_PAGE_BREAK", "EVT_MENU_BREAK") end
local function isExit(e) return is(e, "EVT_VIRTUAL_EXIT", "EVT_EXIT_BREAK") end

local function onJump(short)
  if state == "waiting" then
    state = "playing"
    lastTick = getTime()
    acc = 0
  end
  if not trex.jumping and not trex.ducking then
    soundPress()
    startJump(currentSpeed)
    if short then endJump() end
  end
end

local function handleEvent(e)
  if state == "crashed" then
    -- Enough time must pass before the jump key restarts the game.
    if (isJumpUp(e) or isRotary(e)) and (getTime() - crashTime) * 10 >= GAMEOVER_CLEAR_TIME then
      restart()
    end
    return
  end
  if isJumpDown(e) then
    onJump()
  elseif isRotary(e) then
    onJump(true)           -- the rotary has no release event: it is the short jump
  elseif isJumpUp(e) then
    if state == "playing" then endJump() end
  elseif isDuckDown(e) then
    if state == "playing" then
      if trex.jumping then
        setSpeedDrop()
      elseif not trex.ducking then
        setDuck(true)
      end
    end
  elseif isDuckUp(e) then
    trex.speedDrop = false
    setDuck(false)
  end
end

-------------------------------------------------------------------------------
-- Screen
-------------------------------------------------------------------------------

local function drawHud()
  local hi = string.format("HI %05d", actualDistance(highestScore))
  local cur = string.format("%05d", actualDistance(distanceRan))
  if RIGHT then
    if meter.paint then lcd.drawText(W - 1, 1, cur, SMLSIZE + RIGHT) end
    lcd.drawText(W - 30, 1, hi, SMLSIZE + RIGHT)
  else
    lcd.drawText(W - 70, 1, hi, SMLSIZE)
    if meter.paint then lcd.drawText(W - 26, 1, cur, SMLSIZE) end
  end
end

local function drawScene()
  lcd.clear()

  for i = 1, #clouds do
    draw(CLOUD, clouds[i].x, clouds[i].y)
  end
  for i = 1, 2 do
    if hzType[i] == 1 then
      draw(HZ1A, hzX[i], HORIZON_Y)
      draw(HZ1B, hzX[i] + HORIZON_W / 2, HORIZON_Y)
    else
      draw(HZ0A, hzX[i], HORIZON_Y)
      draw(HZ0B, hzX[i] + HORIZON_W / 2, HORIZON_Y)
    end
  end
  for i = 1, #obstacles do
    drawObstacle(obstacles[i])
  end
  drawTrex()

  if state == "waiting" then
    lcd.drawText(1, 1, "ENTER: JUMP", SMLSIZE)
  else
    drawHud()
  end

  if state == "crashed" then
    local s = "G A M E   O V E R"
    lcd.drawText(floor((W - #s * 4) / 2), 22, s, SMLSIZE)
  end
end

local function run(event)
  if isExit(event) then
    return 1
  end
  if event and event ~= 0 then handleEvent(event) end

  local now = getTime()
  if state == "playing" then
    -- getTime() counts 10 ms ticks: run whole 60 Hz frames, as Chrome does.
    acc = acc + (now - lastTick) * 10
    if acc > 100 then acc = 100 end       -- never more than 6 frames per call
    while acc >= MS_PER_FRAME and state == "playing" do
      step(MS_PER_FRAME)
      acc = acc - MS_PER_FRAME
    end
  elseif state == "waiting" then
    trexUpdate((now - lastTick) * 10)
  end
  lastTick = now

  drawScene()
  return 0
end

return { init = init, run = run }

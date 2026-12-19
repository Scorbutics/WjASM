# RATE: frames a second, 0 for no limit. What nativelib/c/test/surface/check.py expects, drawn by the engine: four quadrants and a moving black bar.
require 'LiteRGSS'
window = LiteRGSS::DisplayWindow.new('probe', 720, 400, 1, 32, RATE, false, false, true)
box = lambda do |x, y, w, h, *color|
  image = LiteRGSS::Image.new(w, h)
  image.fill_rect(0, 0, w, h, LiteRGSS::Color.new(*color, 255))
  bitmap = LiteRGSS::Bitmap.new(w, h)  # a sprite given an Image shows nothing
  image.copy_to_bitmap(bitmap)
  LiteRGSS::Sprite.new(window).tap { |s| s.bitmap = bitmap; s.x = x; s.y = y }
end
shown = [box[0, 0, 360, 200, 255, 0, 0], box[360, 0, 360, 200, 0, 255, 0],
         box[0, 200, 360, 200, 0, 0, 255], box[360, 200, 360, 200, 255, 255, 255]]
bar = box[0, 0, 720, 8, 0, 0, 0]
n = longest = 0
clock = -> { Process.clock_gettime(Process::CLOCK_MONOTONIC) }
t = clock.call
loop do
  bar.y = n * 8 % 192
  from = clock.call
  window.update
  longest = [longest, clock.call - from].max
  n += 1
  next unless n % 60 == 0
  now = clock.call
  puts "drawn #{n}, #{((now - t) * 1000 / 60).round(1)} ms a frame, the longest #{(longest * 1000).round} ms, #{shown.size} boxes"
  t = now
  longest = 0
end

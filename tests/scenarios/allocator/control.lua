script.on_init(function()
  local s = game.create_surface("allocator", {seed=12345, peaceful_mode=true})
  s.request_to_generate_chunks({0,0}, 3)
  s.force_generate_chunk_requests()
  s.create_global_electric_network()
  local function entity(name,x,y)
    return assert(s.create_entity{name=name, position={x,y}, force="player"})
  end
  storage.gen = entity("electric-energy-interface", -5, -5)
  -- Start under partial power, then switch to full power for sparse replay.
  storage.gen.power_production = 1200
  storage.gen.energy = 0
  storage.consumers = {}
  -- Two large demand groups exceed the 256-source dispatch minimum.
  for i = 0, 159 do
    local x, y = 4*(i%16), 4*math.floor(i/16)
    table.insert(storage.consumers, entity("inserter", x,y))
    table.insert(storage.consumers, entity("assembling-machine-2", x, y-48))
  end
  storage.radar = entity("radar", -12, -12)
  for i=1,5 do
    local lab = entity("lab", -20, 5*i)
    lab.insert{name="automation-science-pack",count=4}
    entity("electric-furnace", -28, 5*i)
  end
  game.forces.player.technologies["automation-science-pack"].researched = true
  assert(game.forces.player.add_research("automation"))
  storage.sectors = 0
end)

script.on_event(defines.events.on_sector_scanned, function(e)
  storage.sectors = storage.sectors + 1
  helpers.write_file("sectors.txt", e.tick..","..e.chunk_position.x..","..e.chunk_position.y.."\n", storage.sectors > 1)
end)

script.on_event(defines.events.on_tick, function(e)
  if e.tick == 60 then storage.gen.power_production = 10000000 end
  if e.tick % 10 == 0 then
    local values = {
      e.tick,
      string.format("%.17g", storage.radar.radar_scan_progress),
      string.format("%.17g", game.forces.player.research_progress)
    }
    for _, entity in ipairs(storage.consumers) do
      values[#values+1] = string.format("%.17g",entity.energy)
    end
    helpers.write_file("state.txt",table.concat(values,",").."\n", e.tick > 10)
  end
  if e.tick == 2200 then
    assert(storage.radar.energy > 0 and storage.consumers[1].energy > 0)
    assert(game.forces.player.technologies["automation"].researched)
    assert(storage.sectors > 0)
    script.finish_test(true)
  end
end)

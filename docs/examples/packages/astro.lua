-- devsweep-package {"format":1,"id":"astro","name":"Astro output","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "astro",
  name = "Astro output",
  version = "1.1.0",
  incremental = true,
  markers = {"astro.config.mjs", "_astro"},
  parameters = {folder = "dist"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["astro.config.mjs"] and d.dirs["_astro"] then
      return {label = "Astro output", classification = "Generated site", score = 60}
    end
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {}, dirs = {["_astro"] = true}}
    if detect(sample, params) then return false end
    sample.parent_files["astro.config.mjs"] = true
    return detect(sample, params).score == 60
  end
}

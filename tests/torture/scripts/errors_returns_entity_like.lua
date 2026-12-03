return setmetatable({}, {__index = function() error("index throws") end})

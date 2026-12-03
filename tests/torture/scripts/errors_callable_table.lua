return {onUpdate = setmetatable({}, {__call = function() error("called") end})}

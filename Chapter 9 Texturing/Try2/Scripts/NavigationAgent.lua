return {
    parameters = {
        target = Vec3(12, 0, 0),
        allowedAreas = 2
    },

    OnInit = function(self)
        self.lastStatus = nil
        self.requestId = Nav.SetDestination(self.entity, self.params.target)
        local direct = Nav.FindPath(self.entity:GetPosition(), self.params.target, {
            allowedAreas = self.params.allowedAreas,
            searchExtents = Vec3(3, 4, 3),
            maxPathPolygons = 512,
            maxStraightPathPoints = 128
        })
        Log("Navigation direct query", direct.status, "waypoints", #direct.waypoints, direct.error)
    end,

    OnUpdate = function(self, dt)
        if Input.IsKeyPressed(Key.R) then
            self.requestId = Nav.SetDestination(self.entity, self.params.target)
            self.lastStatus = nil
        elseif Input.IsKeyPressed(Key.C) then
            Nav.Cancel(self.entity)
        end

        local status, requestId, message = Nav.GetPathStatus(self.entity)
        if status ~= self.lastStatus then
            self.lastStatus = status
            if status then
                local path = Nav.GetPath(self.entity)
                Log("Navigation request", requestId, status, "waypoints", #path.waypoints, message)
            end
        end
    end
}

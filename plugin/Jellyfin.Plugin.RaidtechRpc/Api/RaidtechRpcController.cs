using System.Net.Mime;
using System.Reflection;
using System.Text.Json.Nodes;
using Microsoft.AspNetCore.Authorization;
using Microsoft.AspNetCore.Http;
using Microsoft.AspNetCore.Mvc;
using Microsoft.Extensions.Logging;

namespace Jellyfin.Plugin.RaidtechRpc.Api;

/// <summary>
/// API du widget. L'utilisateur est authentifié par Jellyfin ; le plugin relaie vers le service
/// raidtech-rpc côté serveur avec le secret partagé, en ne transmettant que l'ID utilisateur.
/// </summary>
[ApiController]
[Route("RaidtechRpc")]
public class RaidtechRpcController : ControllerBase
{
    private const string UserIdClaim = "Jellyfin-UserId";
    private readonly IHttpClientFactory _httpClientFactory;
    private readonly ILogger<RaidtechRpcController> _logger;

    public RaidtechRpcController(IHttpClientFactory httpClientFactory, ILogger<RaidtechRpcController> logger)
    {
        _httpClientFactory = httpClientFactory;
        _logger = logger;
    }

    [HttpGet("widget.js")]
    [AllowAnonymous]
    [Produces("application/javascript")]
    public IActionResult Widget()
    {
        var stream = Assembly.GetExecutingAssembly()
            .GetManifestResourceStream(typeof(Plugin).Namespace + ".Web.widget.js");
        if (stream is null)
        {
            return NotFound();
        }

        Response.Headers.CacheControl = "public, max-age=300";
        return File(stream, "application/javascript; charset=utf-8");
    }

    [HttpGet("Status")]
    [Authorize]
    [Produces(MediaTypeNames.Application.Json)]
    public async Task<IActionResult> Status()
    {
        var config = Plugin.Instance!.Configuration;
        var result = await Forward(HttpMethod.Get, "status").ConfigureAwait(false);
        if (result is not ContentResult { StatusCode: 200 } ok || ok.Content is null)
        {
            return result;
        }

        // Ajoute les réglages d'affichage du plugin à l'état renvoyé par le service.
        var node = JsonNode.Parse(ok.Content) as JsonObject ?? new JsonObject();
        node["showButton"] = config.ShowButton;
        node["promptUsers"] = config.PromptUsers;
        node["oidcProviderId"] = config.OidcProviderId;
        return Content(node.ToJsonString(), MediaTypeNames.Application.Json);
    }

    [HttpPost("Toggle")]
    [Authorize]
    public Task<IActionResult> Toggle() => Forward(HttpMethod.Post, "toggle");

    [HttpPost("Snooze")]
    [Authorize]
    public Task<IActionResult> Snooze([FromQuery] int minutes) =>
        Forward(HttpMethod.Post, "snooze", "&minutes=" + Math.Clamp(minutes, 0, 7 * 24 * 60));

    [HttpPost("Unlink")]
    [Authorize]
    public Task<IActionResult> Unlink() => Forward(HttpMethod.Post, "unlink");

    [HttpPost("Link")]
    [Authorize]
    public Task<IActionResult> Link() => Forward(HttpMethod.Post, "link");

    [HttpPost("Dismiss")]
    [Authorize]
    public Task<IActionResult> Dismiss([FromQuery] string? mode) =>
        Forward(HttpMethod.Post, "dismiss", "&mode=" + (mode == "never" ? "never" : "later"));

    private async Task<IActionResult> Forward(HttpMethod method, string action, string extraQuery = "")
    {
        var config = Plugin.Instance!.Configuration;
        if (string.IsNullOrWhiteSpace(config.RpcUrl) || string.IsNullOrWhiteSpace(config.RpcSecret))
        {
            return StatusCode(StatusCodes.Status503ServiceUnavailable, new { error = "not_configured" });
        }

        var userId = User.FindFirst(UserIdClaim)?.Value;
        if (!Guid.TryParse(userId, out var user) || user == Guid.Empty)
        {
            return Unauthorized(new { error = "no_user" });
        }

        var url = $"{config.RpcUrl.TrimEnd('/')}/api/plugin/{action}?user={user:N}{extraQuery}";
        using var request = new HttpRequestMessage(method, url);
        request.Headers.Add("X-Raidtech-Secret", config.RpcSecret);

        try
        {
            var client = _httpClientFactory.CreateClient();
            client.Timeout = TimeSpan.FromSeconds(10);
            using var response = await client.SendAsync(request).ConfigureAwait(false);
            var body = await response.Content.ReadAsStringAsync().ConfigureAwait(false);
            if ((int)response.StatusCode == StatusCodes.Status401Unauthorized)
            {
                _logger.LogWarning("Raidtech RPC : secret refusé par le service ({Url})", config.RpcUrl);
                return StatusCode(StatusCodes.Status503ServiceUnavailable, new { error = "bad_secret" });
            }

            return new ContentResult
            {
                StatusCode = (int)response.StatusCode,
                Content = string.IsNullOrEmpty(body) ? "{}" : body,
                ContentType = MediaTypeNames.Application.Json,
            };
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException)
        {
            _logger.LogWarning(e, "Raidtech RPC : service injoignable ({Url})", config.RpcUrl);
            return StatusCode(StatusCodes.Status502BadGateway, new { error = "rpc_unreachable" });
        }
    }
}

using System.Text;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.Logging;

namespace Jellyfin.Plugin.RaidtechRpc.Injection;

/// <summary>Place le middleware d'injection en tête du pipeline HTTP de Jellyfin.</summary>
public class IndexInjectionStartupFilter : IStartupFilter
{
    public Action<IApplicationBuilder> Configure(Action<IApplicationBuilder> next)
    {
        return app =>
        {
            app.UseMiddleware<IndexInjectionMiddleware>();
            next(app);
        };
    }
}

/// <summary>
/// Ajoute la balise &lt;script&gt; du widget à index.html au moment où Jellyfin le sert.
/// Rien n'est écrit sur disque : la modification survit aux mises à jour de Jellyfin.
/// </summary>
public class IndexInjectionMiddleware
{
    private const string Marker = "RaidtechRpc/widget.js";
    private readonly RequestDelegate _next;
    private readonly ILogger<IndexInjectionMiddleware> _logger;

    public IndexInjectionMiddleware(RequestDelegate next, ILogger<IndexInjectionMiddleware> logger)
    {
        _next = next;
        _logger = logger;
    }

    public async Task InvokeAsync(HttpContext context)
    {
        var path = context.Request.Path.Value ?? string.Empty;
        var isIndex = HttpMethods.IsGet(context.Request.Method)
            && (path.EndsWith("/web/", StringComparison.OrdinalIgnoreCase)
                || path.EndsWith("/web/index.html", StringComparison.OrdinalIgnoreCase));
        var config = Plugin.Instance?.Configuration;
        if (!isIndex || config is null || !config.Enabled)
        {
            await _next(context).ConfigureAwait(false);
            return;
        }

        // Réponse non compressée et jamais « 304 », pour pouvoir modifier le HTML à chaque fois.
        context.Request.Headers.Remove("Accept-Encoding");
        context.Request.Headers.Remove("If-None-Match");
        context.Request.Headers.Remove("If-Modified-Since");

        var original = context.Response.Body;
        using var buffer = new MemoryStream();
        context.Response.Body = buffer;
        try
        {
            await _next(context).ConfigureAwait(false);
        }
        finally
        {
            context.Response.Body = original;
        }

        buffer.Position = 0;
        var contentType = context.Response.ContentType ?? string.Empty;
        if (context.Response.StatusCode == StatusCodes.Status200OK
            && contentType.Contains("text/html", StringComparison.OrdinalIgnoreCase))
        {
            var html = Encoding.UTF8.GetString(buffer.ToArray());
            var end = html.LastIndexOf("</body>", StringComparison.OrdinalIgnoreCase);
            if (end >= 0 && !html.Contains(Marker, StringComparison.Ordinal))
            {
                var version = Plugin.Instance?.Version?.ToString() ?? "0";
                // Chemin relatif à /web/ : respecte l'éventuelle « URL de base » de Jellyfin.
                html = html.Insert(end, $"<script defer src=\"../RaidtechRpc/widget.js?v={version}\"></script>");
            }
            else if (end < 0)
            {
                _logger.LogWarning("Raidtech RPC : balise </body> introuvable dans index.html, widget non injecté");
            }

            var bytes = Encoding.UTF8.GetBytes(html);
            context.Response.ContentLength = bytes.Length;
            context.Response.Headers.Remove("ETag");
            context.Response.Headers.CacheControl = "no-cache";
            await original.WriteAsync(bytes).ConfigureAwait(false);
            return;
        }

        await buffer.CopyToAsync(original).ConfigureAwait(false);
    }
}

#include "http_server/io_context.hpp"
#include "http_server/socket_ops.hpp"

#include <iostream>
#include <stdexcept>
#include <system_error>

int main()
{
    try
    {
        http_server::WinsockRuntime winsock;
        {
            http_server::IoContext context;
            const auto stop_error = context.request_stop();
            if (stop_error)
            {
                throw std::system_error(stop_error, "request IOCP stop");
            }
            if (const auto retry_error = context.request_stop())
            {
                throw std::system_error(retry_error, "retry IOCP stop");
            }
            if (context.request_stop(2) != std::make_error_code(std::errc::invalid_argument))
            {
                throw std::runtime_error("IOCP stop retry must use the original worker count.");
            }
            context.run();
            if (context.pending_operations() != 0)
            {
                throw std::runtime_error("IOCP should have no pending operations after stop.");
            }
        }

        const auto cleanup_error = winsock.cleanup();
        if (cleanup_error)
        {
            throw std::system_error(cleanup_error, "clean up Winsock");
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "IOCP stop dispatch passed.\n";
    return 0;
}
